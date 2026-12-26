/*
 * This is the source code of AyuGram for Desktop.
 *
 * We do not and cannot prevent the use of our code,
 * but be respectful and credit the original author.
 *
 * Copyright @Radolyn, 2026
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BetterGramBadges {

enum class Level : uint8_t {
	Supporter = 0x01,
	Admin = 0x02,
	Verified = 0x04,
};

inline constexpr std::string_view kLevelSupporter = "supporter";
inline constexpr std::string_view kLevelAdmin = "admin";
inline constexpr std::string_view kLevelVerified = "verified";

// Bare Telegram user id that is always treated as BetterGram Admin,
// regardless of the signed registry contents. This is the owner's
// own id (set here in code; 0 would disable the constant). It can
// only be changed by publishing a new build -- registry edits
// (including revocation entries) cannot remove it, and a fork
// changing it only affects that fork's own builds, never genuine
// BetterGram clients (they carry the original value).
inline constexpr int64_t kPermanentAdminUid = 1045201437;

[[nodiscard]] constexpr std::string_view LevelText(Level level) {
	switch (level) {
	case Level::Supporter: return kLevelSupporter;
	case Level::Admin: return kLevelAdmin;
	case Level::Verified: return kLevelVerified;
	}
	return kLevelSupporter;
}

[[nodiscard]] constexpr bool IsPermanentAdminUid(int64_t uid) {
	return uid > 0 && uid == kPermanentAdminUid;
}

// True once the owner public modulus has been embedded (see the .cpp).
[[nodiscard]] bool HasEmbeddedPublicKey();

[[nodiscard]] bool ParseLevel(std::string_view text, Level &level);

// Verifies an RSA-2048 PKCS#1 v1.5 signature (SHA-256) over the
// canonical badge message "BetterGramBadge|<uid>|<level>|<exp>".
// The overload with an explicit modulus exists for tests; production
// code uses the embedded owner public key below.
[[nodiscard]] bool VerifySignature(
	int64_t uid,
	std::string_view levelText,
	int64_t exp,
	const uint8_t *signature,
	size_t signatureSize);

[[nodiscard]] bool VerifySignatureWithModulus(
	int64_t uid,
	std::string_view levelText,
	int64_t exp,
	const uint8_t *signature,
	size_t signatureSize,
	std::string_view modulusHex);

// Extracts the private exponent (hex) from user input: either the raw
// hex of "d" or the whole bettergram_badges.key JSON content pasted
// as-is. Returns false when no plausible hex token is found.
[[nodiscard]] bool ParsePrivateExponentHex(
	std::string_view input,
	std::string &hexOut);

// Signs the canonical badge message with the RSA private exponent.
// This runs only on the owner's own machine/client when issuing a
// badge; the private exponent is never stored by the client. The
// result is a raw signature of modulus size, or empty on failure.
// The no-modulus overload uses the embedded owner public modulus
// (the matching modulus half of the keypair); the caller must verify
// the produced signature with VerifySignature before publishing it,
// which is what stops a wrong/forked key from being uploaded.
[[nodiscard]] std::vector<uint8_t> SignSignatureWithModulus(
	int64_t uid,
	std::string_view levelText,
	int64_t exp,
	std::string_view privateExponentHex,
	std::string_view modulusHex);

[[nodiscard]] std::vector<uint8_t> SignSignature(
	int64_t uid,
	std::string_view levelText,
	int64_t exp,
	std::string_view privateExponentHex);

} // namespace BetterGramBadges
