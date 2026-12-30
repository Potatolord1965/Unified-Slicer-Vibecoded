#pragma once

#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Syncs cloud sign-ins with the Unified Monitor phone app: the computer serves its own once, encrypted,
// on the local network, shows a QR code holding the address and the key, and takes the phone's back.
// See docs/HLSD/phone-sign-in.md.
namespace Slic3r { namespace PhoneSignIn {

// Bambu's networking plugin keeps its tokens to itself, so the session its sign-in page reports
// (the "user_login" message) is also kept here, sealed with SecretBox, for the phone.
struct BambuSession
{
    std::string access_token;
    std::string refresh_token;
    std::string user_id;
    std::string name;
    // The whole "user_login" message, to sign the plugin in to this account again (account switching).
    std::string login_message;
};
void         remember_bambu_login(const std::string& user_login_message);
void         forget_bambu_login();
BambuSession bambu_session();

// A printer-service account, with its sign-in in the shape CloudAccountSet keeps for that service.
struct SyncedAccount
{
    std::string    provider; // CloudPrinterProvider::id()
    std::string    key;      // the account's key in the service's CloudAccountSet
    std::string    label;
    nlohmann::json data;
};
// Whether the phone app has a client for a service (CloudPrinterProvider::id()).
bool                       has_phone_client(const std::string& provider);
// The account as the phone app reads it; null when it holds no usable sign-in.
nlohmann::json             to_phone(const SyncedAccount& account);
// The accounts of a payload the phone sent. Unknown services and incomplete accounts are left out.
std::vector<SyncedAccount> from_phone(const std::string& payload);

// AES-256-GCM with a 32-byte key: 12-byte nonce, ciphertext, 16-byte tag. Both throw std::runtime_error.
std::string seal(const std::string& key, const std::string& plain, const std::string& aad);
std::string unseal(const std::string& key, const std::string& sealed, const std::string& aad);
std::string base64url(const std::string& bytes);

// Serves one payload, once, to the phone that scanned qr_text(), then takes one payload back from it
// and closes. Runs on its own thread.
class Server
{
public:
    // Delivered: the phone has the payload and may still answer. Received: it answered. Unanswered: it
    // didn't in time.
    enum class State { Idle, Waiting, Delivered, Received, Unanswered, Expired, Failed };

    Server();
    ~Server();
    Server(const Server&)            = delete;
    Server& operator=(const Server&) = delete;

    // Seals `payload` with a new key and listens on a free port for `lifetime`, answering only
    // phones on this computer's private networks; the phone then has `lifetime` again to answer.
    // Any earlier offer is withdrawn. False with
    // `error` when nothing could be served (no private network, no port).
    bool        start(const std::string& payload, std::chrono::seconds lifetime, std::string& error);
    void        stop();
    State       state() const;
    // unifiedslicer://signin?v=1&h=<IPv4s>&p=<port>&i=<id>&k=<key>
    std::string qr_text() const;
    // The address of the device that took the offer, once Delivered.
    std::string delivered_to() const;
    // What the phone sent back, once Received; empty when already taken.
    std::string take_received();

private:
    struct Impl;
    std::unique_ptr<Impl> m;
};

}} // namespace Slic3r::PhoneSignIn
