// The layout follows UVtools' CTBEncryptedFile.cs (Copyright (c) Tiago Conceição, sn4k3; AGPLv3).
#include "ChituboxCTBEncrypted.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <openssl/aes.h>
#include <openssl/sha.h>

#include "ChituboxCTB.hpp"
#include "SLAArchiveFormats.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

namespace {

constexpr uint32_t     CTBE_MAGIC_CTB_ENCRYPTED = 0x12FD0107;
constexpr uint32_t     CTBE_HEADER_SIZE         = 48;
constexpr uint32_t     CTBE_SETTINGS_SIZE       = 288;
constexpr uint32_t     CTBE_PREVIEW_SIZE        = 16;
constexpr uint32_t     CTBE_RESIN_PARAMS_SIZE   = 40; // without the strings that follow it
constexpr uint32_t     CTBE_LAYER_POINTER_SIZE  = 16;
constexpr uint32_t     CTBE_LAYER_DEF_SIZE      = 88;
constexpr uint32_t     CTBE_LAYER_XOR_KEY       = 0xEFBEADDE;
constexpr uint64_t     CTBE_CHECKSUM            = 0xCAFEBABE;
constexpr uint8_t      CTBE_PER_LAYER_SETTINGS  = 0x40;
constexpr unsigned int CTBE_LARGE_PREVIEW_W     = 400;
constexpr unsigned int CTBE_LARGE_PREVIEW_H     = 300;
constexpr unsigned int CTBE_SMALL_PREVIEW_W     = 200;
constexpr unsigned int CTBE_SMALL_PREVIEW_H     = 125;

// Chitubox's AES-256 key and IV, as UVtools and mslicer publish them.
constexpr std::array<uint8_t, 32> CTBE_AES_KEY_BYTES = {0xD0, 0x5B, 0x8E, 0x33, 0x71, 0xDE, 0x3D, 0x1A, 0xE5, 0x4F, 0x22,
                                                   0xDD, 0xDF, 0x5B, 0xFD, 0x94, 0xAB, 0x5D, 0x64, 0x3A, 0x9D, 0x7E,
                                                   0xBF, 0xAF, 0x42, 0x03, 0xF3, 0x10, 0xD8, 0x52, 0x2A, 0xEA};
constexpr std::array<uint8_t, 16> CTBE_AES_IV_BYTES  = {0x0F, 0x01, 0x0A, 0x05, 0x05, 0x0B, 0x06, 0x07,
                                                   0x08, 0x06, 0x0A, 0x0C, 0x0C, 0x0D, 0x09, 0x0F};

// The disclaimer Chitubox writes into every file, which its readers expect, 320 bytes without a terminator.
constexpr char CTBE_DISCLAIMER[] = "Layout and record format for the ctb and cbddlp file types are the copyrighted programs or codes of "
                              "CBD Technology (China) Inc..The Customer or User shall not in any manner reproduce, distribute, "
                              "modify, decompile, disassemble, decrypt, extract, reverse engineer, lease, assign, or sublicense "
                              "the said programs or codes.";
static_assert(sizeof(CTBE_DISCLAIMER) - 1 == 320, "The CTB disclaimer is 320 bytes");

std::string config_string(const DynamicPrintConfig &config, const char *key)
{
    const auto *opt = config.option<ConfigOptionString>(key);
    return opt != nullptr ? opt->value : std::string();
}

} // namespace

void ctb_aes_crypt(std::vector<uint8_t> &data, bool encrypt)
{
    if (data.size() % AES_BLOCK_SIZE != 0)
        throw std::invalid_argument("CTB encryption needs whole AES blocks");
    // The low-level functions, as goo5_checksum() uses MD5: EVP loads OpenSSL's providers, which on Windows
    // need crypt32, a library libslic3r doesn't link.
    AES_KEY key;
    if (encrypt)
        AES_set_encrypt_key(CTBE_AES_KEY_BYTES.data(), 256, &key);
    else
        AES_set_decrypt_key(CTBE_AES_KEY_BYTES.data(), 256, &key);
    std::array<uint8_t, 16> iv = CTBE_AES_IV_BYTES;
    AES_cbc_encrypt(data.data(), data.data(), data.size(), &key, iv.data(), encrypt ? AES_ENCRYPT : AES_DECRYPT);
}

void ChituboxCTBEncryptedArchive::export_print(const std::string    &fname,
                                               const SLAPrint       &print,
                                               const ThumbnailsList &thumbnails,
                                               const std::string & /*projectname*/)
{
    const auto                layer_count = uint32_t(m_layers.size());
    const MSLAPrintSettings   s           = msla_print_settings(print, layer_count);
    const DynamicPrintConfig &config      = print.full_print_config();
    const std::string         machine     = config_string(config, "printer_model");
    const std::string         resin_name  = config_string(config, "sla_material_settings_id");
    const std::string         resin_type  = config_string(config, "material_type");
    const auto               *density_opt = config.option<ConfigOptionFloat>("material_density");
    const float density = s.volume_ml > 0.f ? s.weight_g / s.volume_ml : density_opt != nullptr ? float(density_opt->value) : 1.f;
    const bool  v5      = m_version >= 5;

    const std::vector<uint8_t> large_preview = ctb_encode_preview(thumbnails, CTBE_LARGE_PREVIEW_W, CTBE_LARGE_PREVIEW_H);
    const std::vector<uint8_t> small_preview = ctb_encode_preview(thumbnails, CTBE_SMALL_PREVIEW_W, CTBE_SMALL_PREVIEW_H);
    const uint32_t large_offset    = CTBE_HEADER_SIZE + CTBE_SETTINGS_SIZE;
    const uint32_t small_offset    = large_offset + CTBE_PREVIEW_SIZE + uint32_t(large_preview.size());
    const uint32_t machine_offset  = small_offset + CTBE_PREVIEW_SIZE + uint32_t(small_preview.size());
    const uint32_t disclaimer_offs = machine_offset + uint32_t(machine.size());
    const uint32_t resin_offset    = disclaimer_offs + uint32_t(sizeof(CTBE_DISCLAIMER) - 1);
    const uint32_t resin_size      = v5 ? CTBE_RESIN_PARAMS_SIZE + uint32_t(resin_type.size() + resin_name.size() + machine.size()) : 0;
    const uint32_t pointers_offset = resin_offset + resin_size;

    // The settings, encrypted once they are complete.
    MSLABuffer set(false);
    set.u32(uint32_t(CTBE_CHECKSUM));
    set.u32(uint32_t(CTBE_CHECKSUM >> 32));
    set.u32(pointers_offset);
    set.f32(s.display_width_mm);
    set.f32(s.display_height_mm);
    set.f32(s.machine_z_mm);
    set.u32(0);
    set.u32(0);
    set.f32(layer_count > 0 ? s.layer_z(layer_count - 1) : 0.f); // total height
    set.f32(s.layer_height_mm);
    set.f32(s.exposure_s);
    set.f32(s.bottom_exposure_s);
    set.f32(0.f); // light-off delay: the waits below time the pauses
    set.u32(s.bottom_layers);
    set.u32(s.res_x);
    set.u32(s.res_y);
    set.u32(layer_count);
    set.u32(large_offset);
    set.u32(small_offset);
    set.u32(s.print_time_s);
    set.u32(m_cfg.display_mirror_x.getBool() ? 1 : 0); // projector type: the layer images are mirrored
    // The lift heights are the whole lift, both stages.
    set.f32(s.lift1(true) + s.lift2(true));
    set.f32(s.lift1_speed(true));
    set.f32(s.lift1(false) + s.lift2(false));
    set.f32(s.lift1_speed(false));
    set.f32(s.retract_speed);
    set.f32(s.volume_ml);
    set.f32(s.weight_g);
    set.f32(s.cost);
    set.f32(0.f); // bottom light-off delay
    set.u32(1);
    set.u16(255); // light PWM
    set.u16(255); // bottom light PWM
    set.u32(CTBE_LAYER_XOR_KEY);
    set.f32(s.lift2(true));
    set.f32(s.lift2_speed_stored(true));
    set.f32(s.lift2(false));
    set.f32(s.lift2_speed_stored(false));
    set.f32(s.retract2(false));
    set.f32(s.retract2_speed_stored(false));
    set.f32(s.wait_after_lift);
    set.u32(machine_offset);
    set.u32(uint32_t(machine.size()));
    set.u8(0x0F); // anti-aliasing flag: the layers hold gray levels
    set.u16(0);
    set.u8(s.has_layer_settings() ? CTBE_PER_LAYER_SETTINGS : 0); // for layers with their own exposure time or height
    set.u32(uint32_t(std::chrono::duration_cast<std::chrono::minutes>(std::chrono::system_clock::now().time_since_epoch()).count()));
    set.u32(1);                        // anti-aliasing level
    set.f32(s.wait_before_exposure);   // rest after retract
    set.f32(s.wait_after_lift);        // rest after lift, second copy
    set.u32(0);                        // transition layers
    set.f32(s.retract_speed);          // bottom retract speed
    set.f32(s.retract2_speed_stored(true));
    set.u32(0);
    set.f32(4.f);
    set.u32(0);
    set.f32(4.f);
    set.f32(s.wait_before_exposure);   // rest after retract, second copy
    set.f32(s.wait_after_lift);        // rest after lift, third copy
    set.f32(s.wait_after_exposure);    // rest before lift
    set.f32(s.retract2(true));         // bottom second retract stage
    set.u32(0);
    set.u32(0);
    set.u32(4);
    set.u32(layer_count > 0 ? layer_count - 1 : 0); // last layer index
    for (int i = 0; i < 4; ++i)
        set.u32(0);
    set.u32(disclaimer_offs);
    set.u32(uint32_t(sizeof(CTBE_DISCLAIMER) - 1));
    set.u32(0);
    set.u32(v5 ? resin_offset : 0);
    set.u32(0);
    set.u32(0);
    if (set.size() != CTBE_SETTINGS_SIZE)
        throw std::logic_error("CTB settings have the wrong size");
    std::vector<uint8_t> settings = set.data();
    ctb_aes_crypt(settings, true);

    MSLABuffer out(false);
    // The header; the signature's address is filled in once the layers are written.
    out.u32(CTBE_MAGIC_CTB_ENCRYPTED);
    out.u32(CTBE_SETTINGS_SIZE);
    out.u32(CTBE_HEADER_SIZE);
    out.u32(0);
    out.u32(m_version);
    out.u32(0); // signature size
    out.u32(0); // signature address
    out.u32(0);
    out.u16(1);
    out.u16(1);
    out.u32(0);
    out.u32(42);
    out.u32(0);
    out.bytes(settings.data(), settings.size());

    for (const auto &[preview, w, h, offset] : {std::tuple(&large_preview, CTBE_LARGE_PREVIEW_W, CTBE_LARGE_PREVIEW_H, large_offset),
                                                std::tuple(&small_preview, CTBE_SMALL_PREVIEW_W, CTBE_SMALL_PREVIEW_H, small_offset)}) {
        out.u32(w);
        out.u32(h);
        out.u32(offset + CTBE_PREVIEW_SIZE);
        out.u32(uint32_t(preview->size()));
        out.bytes(preview->data(), preview->size());
    }
    out.bytes(machine.data(), machine.size());
    out.bytes(CTBE_DISCLAIMER, sizeof(CTBE_DISCLAIMER) - 1);

    if (v5) {
        // The resin parameters, then the resin type, the resin name and the machine name they point at.
        const uint32_t type_offset = resin_offset + CTBE_RESIN_PARAMS_SIZE;
        const uint32_t name_offset = type_offset + uint32_t(resin_type.size());
        out.u32(0);
        out.u32(0); // resin color, BGRA
        out.u32(name_offset + uint32_t(resin_name.size())); // machine name address
        out.u32(uint32_t(resin_type.size()));
        out.u32(type_offset);
        out.u32(uint32_t(resin_name.size()));
        out.u32(name_offset);
        out.u32(uint32_t(machine.size()));
        out.f32(density);
        out.u32(0);
        out.bytes(resin_type.data(), resin_type.size());
        out.bytes(resin_name.data(), resin_name.size());
        out.bytes(machine.data(), machine.size());
    }

    // The layer pointers, then each layer's definition followed by its data.
    out.reserve_layers(m_layers);
    const size_t pointers = out.size();
    for (uint32_t i = 0; i < layer_count * CTBE_LAYER_POINTER_SIZE; ++i)
        out.u8(0);
    for (uint32_t i = 0; i < layer_count; ++i) {
        const bool   bottom = s.is_bottom(i);
        const auto  *rle    = static_cast<const uint8_t *>(m_layers[i].data());
        const size_t size   = m_layers[i].size();

        // Addresses past 4 GiB count in pages of 4 GiB.
        const uint64_t def_at  = out.size();
        const uint64_t data_at = def_at + CTBE_LAYER_DEF_SIZE;
        MSLABuffer     pointer(false);
        pointer.u32(uint32_t(def_at));
        pointer.u32(uint32_t(def_at >> 32));
        pointer.u32(CTBE_LAYER_DEF_SIZE);
        pointer.u32(0);
        out.set_bytes(pointers + size_t(i) * CTBE_LAYER_POINTER_SIZE, pointer.data());

        out.u32(CTBE_LAYER_DEF_SIZE);
        out.f32(s.layer_z(i));
        out.f32(s.exposure(i));
        out.f32(0.f); // light-off delay
        out.u32(uint32_t(data_at));
        out.u32(uint32_t(data_at >> 32));
        out.u32(uint32_t(size));
        out.u32(0);
        out.u32(0); // the layer data is not AES encrypted
        out.u32(0);
        out.f32(s.lift1(bottom) + s.lift2(bottom));
        out.f32(s.lift1_speed(bottom));
        out.f32(s.lift2(bottom));
        out.f32(s.lift2_speed_stored(bottom));
        out.f32(s.retract_speed);
        out.f32(s.retract2(bottom));
        out.f32(s.retract2_speed_stored(bottom));
        out.f32(s.wait_after_exposure);  // rest before lift
        out.f32(s.wait_after_lift);      // rest after lift
        out.f32(s.wait_before_exposure); // rest after retract
        out.f32(255.f);                  // light PWM
        out.u32(0);
        // Scrambled in place, in the file.
        const size_t at = out.size();
        out.bytes(rle, size);
        ctb_crypt_layer(CTBE_LAYER_XOR_KEY, i, out.bytes_at(at), size);
    }

    if (v5) {
        out.u32(0x422052FA);
        out.u32(0);
    }
    // The signature: the checksum's SHA-256 hash, encrypted.
    std::vector<uint8_t> hash(SHA256_DIGEST_LENGTH);
    std::array<uint8_t, 8> checksum{};
    for (size_t i = 0; i < checksum.size(); ++i)
        checksum[i] = uint8_t(CTBE_CHECKSUM >> (8 * i));
    SHA256(checksum.data(), checksum.size(), hash.data());
    ctb_aes_crypt(hash, true);
    out.set_u32(20, uint32_t(hash.size()));
    out.set_u32(24, uint32_t(out.size()));
    out.bytes(hash.data(), hash.size());
    out.u32(0x6D4232B3);
    out.save(fname);
}

} // namespace Slic3r
