#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "ChituboxCTB.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/SLAPrint.hpp"

namespace Slic3r {

// The encrypted Chitubox CTB format, versions 4 and 5, which newer ChiTu boards require (Elegoo Mars 3 and
// Saturn 2/8K/S, Phrozen Sonic 8K models, EPAX, Nova3D Whale3 Pro). The settings and the signature are
// encrypted with AES-256-CBC under the key built into Chitubox; the layers use the same run-length encoding
// and scrambling as version 3. The layout follows UVtools' CTBEncryptedFile (AGPLv3).
class ChituboxCTBEncryptedArchive : public ChituboxCTBArchive
{
    uint32_t m_version;

public:
    ChituboxCTBEncryptedArchive(const SLAPrinterConfig &cfg, uint32_t version) : ChituboxCTBArchive(cfg), m_version(version) {}

    void export_print(const std::string    &fname,
                      const SLAPrint       &print,
                      const ThumbnailsList &thumbnails,
                      const std::string    &projectname = "") override;
};

// Encrypts (or decrypts) data in place with AES-256-CBC under Chitubox's key. The size must be a multiple of 16.
void ctb_aes_crypt(std::vector<uint8_t> &data, bool encrypt);

} // namespace Slic3r
