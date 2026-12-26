#pragma once

// Duress mode: the duress PIN hides the real biscuit data instead of redirecting every path.
// The real /biscuit tree (and the password store) moves to a hidden vault; a decoy tree takes
// its place. The main PIN at the boot lock moves everything back. Both are directory renames,
// so they are instant and survive power loss (active() is simply "the vault exists").
namespace duress {

constexpr const char* DATA_DIR = "/biscuit";
constexpr const char* VAULT_DIR = "/.biscuit_vault";  // dot name: hidden from file browsers and the web UI
constexpr const char* DECOY_DIR = "/biscuit_safe";    // decoy contents kept between duress sessions

bool active();
void enter();
void leave();

// Where the boot lock reads the PIN config: inside the vault while duress is active.
const char* lockConfigPath();

}  // namespace duress
