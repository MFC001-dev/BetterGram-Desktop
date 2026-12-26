/*
 * This is the source code of AyuGram for Desktop.
 *
 * We do not and cannot prevent the use of our code,
 * but be respectful and credit the original author.
 *
 * Copyright @Radolyn, 2026
 */
#include "ayu/features/badges/bettergram_badges.h"

#include <array>
#include <cstring>
#include <string>
#include <vector>

namespace BetterGramBadges {
namespace {

// Owner public modulus (hex), produced by badge_admin.py genkey.
// The matching private key never leaves the owner's machine and is
// never committed to any repository (original or fork). Genuine
// BetterGram clients verify badge signatures only against this
// embedded modulus, so a fork that substitutes its own keypair can
// only ever please its own builds -- its signatures are rejected
// here. This value is the public modulus printed by the owner's
// genkey run; to rotate keys, generate a new pair and replace it
// (all signatures made with the old private key then stop verifying).
constexpr std::string_view kModulusHex = "8067b8b39005b238827017acf57f20527afa3647477e531210bc165a3e7abd5bcb360539a464915fdd6b8eac0991f5ed5a42e058f51853e4200d4e539a84f26b65be7e33a191af961555963f69014b6f72b4ebd887ff7d338d23703522b467fda6a95cc3cf01991bd358ba949a5d4edd612230781ee31dd7e36226c7d9e3bf84f79588af57d00c5fe223b1ff2acce48f879592ce822c073e49bad2de01b2ee38360396d20d0fb13326e7e8ae7451569ae411fe7385e2cafc157b424bbe5524a98fbe483bed69d1e62d61e51be3d5ae1c3ca7a82d7977f4339dfaca141470ecfd2a001dcff67cbfe414549e1ff94c3dd33a1038f95546ebb2e20ed5cb98885abb";

constexpr uint32_t kPublicExponent = 65537;

[[nodiscard]] const uint8_t *DigestInfoPrefix(size_t &size) {
	static constexpr uint8_t kPrefix[] = {
		0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
		0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20,
	};
	size = sizeof(kPrefix);
	return kPrefix;
}

// --- Minimal SHA-256 (FIPS 180-4), self-contained on purpose. ---

class Sha256 {
public:
	Sha256() { Reset(); }

	void Reset() {
		_state = {
			0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
			0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
		};
		_bufferSize = 0;
		_totalSize = 0;
	}

	void Update(const uint8_t *data, size_t size) {
		_totalSize += size;
		while (size > 0) {
			const auto take = std::min(size, sizeof(_buffer) - _bufferSize);
			std::memcpy(_buffer.data() + _bufferSize, data, take);
			_bufferSize += take;
			data += take;
			size -= take;
			if (_bufferSize == sizeof(_buffer)) {
				Transform(_buffer.data());
				_bufferSize = 0;
			}
		}
	}

	[[nodiscard]] std::array<uint8_t, 32> Finalize() {
		const auto bitLength = _totalSize * 8;
		const uint8_t padStart = 0x80;
		UpdateFinalByte(padStart);
		uint8_t zero = 0;
		while (_bufferSize != 56) {
			UpdateFinalByte(zero);
		}
		for (int i = 7; i >= 0; --i) {
			UpdateFinalByte(static_cast<uint8_t>((bitLength >> (i * 8)) & 0xff));
		}
		std::array<uint8_t, 32> digest{};
		for (size_t i = 0; i < _state.size(); ++i) {
			for (int j = 3; j >= 0; --j) {
				digest[i * 4 + (3 - j)] = static_cast<uint8_t>(
					(_state[i] >> (j * 8)) & 0xff);
			}
		}
		return digest;
	}

private:
	void UpdateFinalByte(uint8_t byte) {
		_buffer[_bufferSize++] = byte;
		if (_bufferSize == sizeof(_buffer)) {
			Transform(_buffer.data());
			_bufferSize = 0;
		}
	}

	static uint32_t RotateRight(uint32_t x, uint32_t n) {
		return (x >> n) | (x << (32 - n));
	}

	void Transform(const uint8_t *chunk) {
		static constexpr uint32_t k[64] = {
			0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5,
			0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
			0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
			0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
			0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
			0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
			0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
			0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
			0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
			0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
			0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
			0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
			0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5,
			0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
			0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
			0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
		};
		uint32_t w[64];
		for (int i = 0; i < 16; ++i) {
			w[i] = (uint32_t(chunk[i * 4]) << 24)
				| (uint32_t(chunk[i * 4 + 1]) << 16)
				| (uint32_t(chunk[i * 4 + 2]) << 8)
				| uint32_t(chunk[i * 4 + 3]);
		}
		for (int i = 16; i < 64; ++i) {
			const auto s0 = RotateRight(w[i - 15], 7)
				^ RotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
			const auto s1 = RotateRight(w[i - 2], 17)
				^ RotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
			w[i] = w[i - 16] + s0 + w[i - 7] + s1;
		}
		uint32_t a = _state[0], b = _state[1], c = _state[2], d = _state[3];
		uint32_t e = _state[4], f = _state[5], g = _state[6], h = _state[7];
		for (int i = 0; i < 64; ++i) {
			const auto s1 = RotateRight(e, 6)
				^ RotateRight(e, 11) ^ RotateRight(e, 25);
			const auto ch = (e & f) ^ (~e & g);
			const auto temp1 = h + s1 + ch + k[i] + w[i];
			const auto s0 = RotateRight(a, 2)
				^ RotateRight(a, 13) ^ RotateRight(a, 22);
			const auto maj = (a & b) ^ (a & c) ^ (b & c);
			const auto temp2 = s0 + maj;
			h = g;
			g = f;
			f = e;
			e = d + temp1;
			d = c;
			c = b;
			b = a;
			a = temp1 + temp2;
		}
		_state[0] += a;
		_state[1] += b;
		_state[2] += c;
		_state[3] += d;
		_state[4] += e;
		_state[5] += f;
		_state[6] += g;
		_state[7] += h;
	}

	std::array<uint32_t, 8> _state{};
	std::array<uint8_t, 64> _buffer{};
	size_t _bufferSize = 0;
	uint64_t _totalSize = 0;
};

[[nodiscard]] std::array<uint8_t, 32> Sha256Of(const uint8_t *data, size_t size) {
	auto hash = Sha256();
	hash.Update(data, size);
	return hash.Finalize();
}

// --- Minimal big unsigned integer (little-endian 32-bit limbs). ---
// Only what RSA verification with e = 65537 needs: compare, subtract,
// add-mod and square/multiply mod. Numbers stay below the modulus in
// AddMod inputs by invariant, so one conditional subtraction suffices.

using Big = std::vector<uint32_t>;

void Trim(Big &a) {
	while (!a.empty() && a.back() == 0) {
		a.pop_back();
	}
}

[[nodiscard]] int Compare(const Big &a, const Big &b) {
	if (a.size() != b.size()) {
		return a.size() < b.size() ? -1 : 1;
	}
	for (int i = static_cast<int>(a.size()) - 1; i >= 0; --i) {
		if (a[i] != b[i]) {
			return a[i] < b[i] ? -1 : 1;
		}
	}
	return 0;
}

void SubInPlace(Big &a, const Big &b) {
	// Requires a >= b.
	int64_t borrow = 0;
	for (size_t i = 0; i < a.size(); ++i) {
		const auto bi = int64_t(i < b.size() ? b[i] : 0);
		auto diff = int64_t(a[i]) - bi - borrow;
		if (diff < 0) {
			diff += (int64_t(1) << 32);
			borrow = 1;
		} else {
			borrow = 0;
		}
		a[i] = static_cast<uint32_t>(diff);
	}
	Trim(a);
}

void AddInPlace(Big &a, const Big &b) {
	uint64_t carry = 0;
	if (a.size() < b.size()) {
		a.resize(b.size(), 0);
	}
	for (size_t i = 0; i < a.size(); ++i) {
		const auto cur = uint64_t(a[i])
			+ uint64_t(i < b.size() ? b[i] : 0) + carry;
		a[i] = static_cast<uint32_t>(cur);
		carry = cur >> 32;
	}
	if (carry) {
		a.push_back(static_cast<uint32_t>(carry));
	}
}

[[nodiscard]] Big AddMod(const Big &a, const Big &b, const Big &mod) {
	// Requires a, b < mod.
	Big result = a;
	AddInPlace(result, b);
	if (Compare(result, mod) >= 0) {
		SubInPlace(result, mod);
	}
	Trim(result);
	return result;
}

[[nodiscard]] Big MulMod(const Big &a, const Big &b, const Big &mod) {
	// Requires a < mod. Double-and-add over the bits of b.
	Big result;
	Big base = a;
	Trim(base);
	for (size_t i = 0; i < b.size(); ++i) {
		for (int bit = 0; bit < 32; ++bit) {
			if ((b[i] >> bit) & 1u) {
				result = AddMod(result, base, mod);
			}
			base = AddMod(base, base, mod);
		}
	}
	return result;
}

[[nodiscard]] Big ModPow(Big base, uint32_t exponent, const Big &mod) {
	if (mod.size() == 1 && mod[0] == 1) {
		return {};
	}
	Big result{ 1 };
	while (exponent > 0) {
		if (exponent & 1u) {
			result = MulMod(result, base, mod);
		}
		exponent >>= 1;
		if (exponent) {
			base = MulMod(base, base, mod);
		}
	}
	return result;
}

[[nodiscard]] Big MulFull(const Big &a, const Big &b) {
	if (a.empty() || b.empty()) {
		return {};
	}
	Big result(a.size() + b.size(), 0);
	for (size_t i = 0; i < a.size(); ++i) {
		uint64_t carry = 0;
		for (size_t j = 0; j < b.size(); ++j) {
			const auto cur = uint64_t(result[i + j])
				+ uint64_t(a[i]) * uint64_t(b[j])
				+ carry;
			result[i + j] = static_cast<uint32_t>(cur);
			carry = cur >> 32;
		}
		auto k = i + b.size();
		while (carry) {
			const auto cur = uint64_t(result[k]) + carry;
			result[k] = static_cast<uint32_t>(cur);
			carry = cur >> 32;
			++k;
		}
	}
	Trim(result);
	return result;
}

[[nodiscard]] uint32_t MontgomeryNPrime(const Big &mod) {
	// -mod[0]^{-1} mod 2^32 by Newton iteration (mod is odd).
	uint32_t inv = 1;
	for (int i = 0; i < 5; ++i) {
		inv = inv * (2 - mod[0] * inv);
	}
	return uint32_t(0 - inv);
}

[[nodiscard]] Big MontgomeryReduce(Big t, const Big &mod, uint32_t nprime) {
	const auto limbs = mod.size();
	t.resize(2 * limbs + 2, 0);
	for (size_t i = 0; i < limbs; ++i) {
		const auto m = uint64_t(uint32_t(t[i]) * nprime);
		if (m == 0) {
			continue;
		}
		uint64_t carry = 0;
		for (size_t j = 0; j < limbs; ++j) {
			const auto cur = uint64_t(t[i + j])
				+ m * uint64_t(mod[j])
				+ carry;
			t[i + j] = static_cast<uint32_t>(cur);
			carry = cur >> 32;
		}
		auto k = i + limbs;
		while (carry) {
			const auto cur = uint64_t(t[k]) + carry;
			t[k] = static_cast<uint32_t>(cur);
			carry = cur >> 32;
			++k;
		}
	}
	Big result(t.begin() + limbs, t.begin() + 2 * limbs + 1);
	Trim(result);
	if (Compare(result, mod) >= 0) {
		SubInPlace(result, mod);
	}
	Trim(result);
	return result;
}

[[nodiscard]] Big ModPowBig(const Big &base, const Big &exponent, const Big &mod) {
	if (mod.size() == 1 && mod[0] == 1) {
		return {};
	}
	auto trimmedExponent = exponent;
	Trim(trimmedExponent);
	if (trimmedExponent.empty()) {
		return Big{ 1 };
	}

	// Locate the most significant set bit of the exponent.
	auto topLimb = int(trimmedExponent.size()) - 1;
	auto topBit = 31;
	while (topBit > 0 && !((trimmedExponent[topLimb] >> topBit) & 1u)) {
		--topBit;
	}

	// Montgomery multiplication for the production RSA-2048 modulus:
	// signing with a 2048-bit exponent through the double-and-add
	// MulMod above would take minutes in a debug build.
	if (mod.size() == 64 && (mod[0] & 1u)) {
		const auto limbs = mod.size();
		const auto nprime = MontgomeryNPrime(mod);

		auto rMod = Big{ 1 };
		for (size_t i = 0; i < 32 * limbs; ++i) {
			rMod = AddMod(rMod, rMod, mod);
		}
		const auto toMontgomery = [&](const Big &value) {
			auto t = MulMod(MulMod(value, rMod, mod), rMod, mod);
			t.resize(2 * limbs, 0);
			return MontgomeryReduce(std::move(t), mod, nprime);
		};
		const auto baseMont = toMontgomery(base);
		auto resultMont = rMod;
		const auto montMul = [&](const Big &x, const Big &y) {
			return MontgomeryReduce(MulFull(x, y), mod, nprime);
		};

		for (int limb = topLimb; limb >= 0; --limb) {
			for (int bit = topBit; bit >= 0; --bit) {
				resultMont = montMul(resultMont, resultMont);
				if ((trimmedExponent[limb] >> bit) & 1u) {
					resultMont = montMul(resultMont, baseMont);
				}
			}
			topBit = 31;
		}
		resultMont.resize(2 * limbs, 0);
		return MontgomeryReduce(std::move(resultMont), mod, nprime);
	}

	Big result{ 1 };
	for (int limb = topLimb; limb >= 0; --limb) {
		for (int bit = topBit; bit >= 0; --bit) {
			result = MulMod(result, result, mod);
			if ((trimmedExponent[limb] >> bit) & 1u) {
				result = MulMod(result, base, mod);
			}
		}
		topBit = 31;
	}
	return result;
}

[[nodiscard]] Big FromHex(std::string_view hex) {
	Big result;
	auto pos = int(hex.size());
	while (pos > 0) {
		const auto take = std::min(8, pos);
		const auto start = pos - take;
		uint32_t limb = 0;
		for (int i = start; i < pos; ++i) {
			const auto c = hex[i];
			uint32_t digit = 0;
			if (c >= '0' && c <= '9') {
				digit = uint32_t(c - '0');
			} else if (c >= 'a' && c <= 'f') {
				digit = uint32_t(c - 'a' + 10);
			} else if (c >= 'A' && c <= 'F') {
				digit = uint32_t(c - 'A' + 10);
			} else {
				return {};
			}
			limb = (limb << 4) | digit;
		}
		result.push_back(limb);
		pos = start;
	}
	Trim(result);
	return result;
}

[[nodiscard]] Big FromBytesBE(const uint8_t *data, size_t size) {
	Big result;
	auto pos = int(size);
	while (pos > 0) {
		const auto take = std::min(4, pos);
		const auto start = pos - take;
		uint32_t limb = 0;
		for (int i = start; i < pos; ++i) {
			limb = (limb << 8) | uint32_t(data[i]);
		}
		result.push_back(limb);
		pos = start;
	}
	Trim(result);
	return result;
}

[[nodiscard]] size_t ByteLen(const Big &a) {
	if (a.empty()) {
		return 0;
	}
	auto top = a.back();
	size_t bytes = 0;
	while (top > 0) {
		++bytes;
		top >>= 8;
	}
	return (a.size() - 1) * 4 + bytes;
}

[[nodiscard]] std::vector<uint8_t> ToBytesBE(const Big &a, size_t size) {
	std::vector<uint8_t> result(size, 0);
	auto pos = int(size);
	size_t limbIndex = 0;
	while (pos > 0 && limbIndex < a.size()) {
		auto limb = a[limbIndex++];
		for (int i = 0; i < 4 && pos > 0; ++i) {
			result[--pos] = static_cast<uint8_t>(limb & 0xff);
			limb >>= 8;
		}
	}
	return result;
}

} // namespace

[[nodiscard]] std::vector<uint8_t> BuildEncodedMessage(
		int64_t uid,
		std::string_view levelText,
		int64_t exp,
		size_t k) {
	size_t prefixSize = 0;
	const auto *prefix = DigestInfoPrefix(prefixSize);

	const auto message = "BetterGramBadge|"
		+ std::to_string(uid) + "|"
		+ std::string(levelText) + "|"
		+ std::to_string(exp);
	const auto digest = Sha256Of(
		reinterpret_cast<const uint8_t *>(message.data()),
		message.size());

	std::vector<uint8_t> expected;
	expected.reserve(k);
	expected.push_back(0x00);
	expected.push_back(0x01);
	expected.insert(
		expected.end(),
		k - prefixSize - 32 - 3,
		uint8_t(0xff));
	expected.push_back(0x00);
	expected.insert(expected.end(), prefix, prefix + prefixSize);
	expected.insert(expected.end(), digest.begin(), digest.end());
	return expected;
}

bool ParseLevel(std::string_view text, Level &level) {
	if (text == kLevelSupporter) {
		level = Level::Supporter;
		return true;
	}
	if (text == kLevelAdmin) {
		level = Level::Admin;
		return true;
	}
	if (text == kLevelVerified) {
		level = Level::Verified;
		return true;
	}
	return false;
}

bool VerifySignatureWithModulus(
		int64_t uid,
		std::string_view levelText,
		int64_t exp,
		const uint8_t *signature,
		size_t signatureSize,
		std::string_view modulusHex) {
	if (signature == nullptr || signatureSize == 0) {
		return false;
	}
	Level level;
	if (!ParseLevel(levelText, level)) {
		return false;
	}
	const auto modulus = FromHex(modulusHex);
	if (modulus.size() < 2) {
		return false;
	}
	const auto k = ByteLen(modulus);
	if (signatureSize != k) {
		return false;
	}
	const auto sig = FromBytesBE(signature, signatureSize);
	if (Compare(sig, modulus) >= 0) {
		return false;
	}
	const auto recovered = ToBytesBE(
		ModPow(sig, kPublicExponent, modulus), k);

	size_t prefixSize = 0;
	const auto *prefix = DigestInfoPrefix(prefixSize);
	(void)prefix;
	if (k < prefixSize + 32 + 11) {
		return false;
	}
	const auto expected = BuildEncodedMessage(uid, levelText, exp, k);

	uint8_t diff = 0;
	for (size_t i = 0; i < k; ++i) {
		diff = static_cast<uint8_t>(diff | (recovered[i] ^ expected[i]));
	}
	return diff == 0;
}

bool VerifySignature(
		int64_t uid,
		std::string_view levelText,
		int64_t exp,
		const uint8_t *signature,
		size_t signatureSize) {
	return VerifySignatureWithModulus(
		uid, levelText, exp, signature, signatureSize, kModulusHex);
}

bool HasEmbeddedPublicKey() {
	return FromHex(kModulusHex).size() >= 2;
}

[[nodiscard]] bool IsHexChar(char c) {
	return (c >= '0' && c <= '9')
		|| (c >= 'a' && c <= 'f')
		|| (c >= 'A' && c <= 'F');
}

bool ParsePrivateExponentHex(std::string_view input, std::string &hexOut) {
	hexOut.clear();

	// Whole bettergram_badges.key JSON pasted as-is: take the "d" value.
	const auto marker = input.find("\"d\"");
	if (marker != std::string_view::npos) {
		auto pos = input.find(':', marker + 3);
		if (pos != std::string_view::npos) {
			++pos;
			while (pos < input.size()
				&& (input[pos] == ' ' || input[pos] == '\t'
					|| input[pos] == '\n' || input[pos] == '\r'
					|| input[pos] == '"')) {
				++pos;
			}
			const auto start = pos;
			while (pos < input.size() && IsHexChar(input[pos])) {
				++pos;
			}
			if (pos - start >= 64) {
				hexOut.assign(input.substr(start, pos - start));
				return true;
			}
		}
	}

	// Raw exponent hex: the longest whitespace-separated all-hex token.
	std::string_view best;
	size_t i = 0;
	const auto isSpace = [](char c) {
		return c == ' ' || c == '\t' || c == '\n' || c == '\r';
	};
	while (i < input.size()) {
		while (i < input.size() && isSpace(input[i])) {
			++i;
		}
		const auto start = i;
		while (i < input.size() && !isSpace(input[i])) {
			++i;
		}
		const auto token = input.substr(start, i - start);
		auto allHex = token.size() >= 64;
		for (const auto c : token) {
			allHex = allHex && IsHexChar(c);
		}
		if (allHex && token.size() > best.size()) {
			best = token;
		}
	}
	if (!best.empty()) {
		hexOut.assign(best);
		return true;
	}
	return false;
}

std::vector<uint8_t> SignSignatureWithModulus(
		int64_t uid,
		std::string_view levelText,
		int64_t exp,
		std::string_view privateExponentHex,
		std::string_view modulusHex) {
	Level level;
	if (!ParseLevel(levelText, level)) {
		return {};
	}
	const auto modulus = FromHex(modulusHex);
	if (modulus.size() < 2) {
		return {};
	}
	const auto d = FromHex(privateExponentHex);
	if (d.size() < 2 || Compare(d, modulus) >= 0) {
		return {};
	}
	const auto k = ByteLen(modulus);

	size_t prefixSize = 0;
	const auto *prefix = DigestInfoPrefix(prefixSize);
	(void)prefix;
	if (k < prefixSize + 32 + 11) {
		return {};
	}
	const auto encoded = BuildEncodedMessage(uid, levelText, exp, k);
	if (encoded.size() != k) {
		return {};
	}
	const auto m = FromBytesBE(encoded.data(), encoded.size());
	return ToBytesBE(ModPowBig(m, d, modulus), k);
}

std::vector<uint8_t> SignSignature(
		int64_t uid,
		std::string_view levelText,
		int64_t exp,
		std::string_view privateExponentHex) {
	return SignSignatureWithModulus(
		uid, levelText, exp, privateExponentHex, kModulusHex);
}

} // namespace BetterGramBadges
