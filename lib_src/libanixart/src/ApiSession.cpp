#include <anixart/ApiSession.hpp>
#include <anixart/ApiErrors.hpp>
#include <ext/base64.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <random>

namespace anixart {
    using namespace network;
    namespace {
        constexpr char default_user_agent_header[] =
            "User-Agent: AnixartApp/1-26101718 "
            "(Android 17; SDK 37; arm64-v8a; Kernarium Andarium Virtual Device; en)";
        constexpr int android_sdk = 37;  // Matches the default User-Agent.
        constexpr int build_suffix = 1718;
        constexpr std::string_view package_name = "com.swiftsoft.anixartd";
        constexpr std::string_view reversed_signer_md5 = "d32edb7859f7f68c07dc8e47fa7c5aa9";
        constexpr std::string_view alphanumeric =
            "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
        constexpr std::array<int, 3> sign_markers = {81, 56, 31};

        bool is_ascii_digit(char c) {
            return c >= '0' && c <= '9';
        }

        char random_char(std::mt19937& rng, std::string_view alphabet) {
            return alphabet[std::uniform_int_distribution<std::size_t>{0, alphabet.size() - 1}(rng)];
        }

        void append_random_chars(std::string& value, std::mt19937& rng,
                                 std::size_t count, std::string_view alphabet = alphanumeric) {
            for (std::size_t i = 0; i < count; ++i) {
                value += random_char(rng, alphabet);
            }
        }

        void shift_digits(std::string& value, int shift) {
            for (char& c : value) {
                if (is_ascii_digit(c)) {
                    c = static_cast<char>('0' + (c - '0' + 10 - shift) % 10);
                }
            }
        }

        void shift_letters(std::string& value, int shift) {
            const auto alphabet_count = 26;
            for (char& c : value) {
                if (c >= 'a' && c <= 'z') {
                    c = static_cast<char>('a' + (c - 'a' + shift) % alphabet_count);
                } else if (c >= 'A' && c <= 'Z') {
                    c = static_cast<char>('A' + (c - 'A' + shift) % alphabet_count);
                }
            }
        }

        // Build inner block for "Sign" header:
        //   block = [random:6][time noised][random:7][random:4][marker:2][random:7][SDK last digit:1][mode:1][shift:1]
        //   [encoded block][shift:1][random:2][random from separate alphabet:1]
        std::string build_sign_inner_value(std::int64_t unix_seconds, std::mt19937& rng) {
            auto seconds = std::to_string(unix_seconds);
            std::reverse(seconds.begin(), seconds.end());
            const auto time_digits = std::to_string(std::stoll("1" + seconds) + build_suffix);

            std::string payload;
            append_random_chars(payload, rng, 6, "ABCDEFuvwxyz012+!&<)"); // [random:6]
            for (char digit : time_digits) {                              // [time noised: two chars per digit]
                payload += digit;
                payload += random_char(rng, "NOPQRSTUVWXYZabcdefghijklm56789+!&<)");
            }
            append_random_chars(payload, rng, 7, "GHIJKLopqrst34?^(./");  // [random:7]
            append_random_chars(payload, rng, 4, "MNOPQRijklmn56$\\%}@"); // [random:4]
            const auto marker_index = std::uniform_int_distribution<std::size_t>{0, sign_markers.size() - 1}(rng);
            payload += std::to_string(sign_markers[marker_index]);        // [marker:2]
            append_random_chars(payload, rng, 7, "STUVWXYZabcdefgh789+]>{?"); // [random:7]

            const int selector = std::uniform_int_distribution<int>{10, 27}(rng);
            const int mode = selector / 10;
            const int shift = selector % 10;
            const auto shift_digit = static_cast<char>('0' + shift);
            payload += static_cast<char>('0' + android_sdk % 10);         // [SDK last digit:1]
            payload += static_cast<char>('0' + mode);                     // [mode:1]
            payload += shift_digit;                                       // [shift:1]

            // Mode 1: shift all -> base64 encode
            if (mode == 1) {
                shift_digits(payload, shift);
                shift_letters(payload, shift);
                auto encoded = base64::encode_into<std::string>(payload.begin(), payload.end());

                encoded += shift_digit;                             // [shift:1]
                append_random_chars(encoded, rng, 2, "12345+%<&?"); // [random:2]
                encoded += random_char(rng, "&{]#@");               // [random:1]
                return encoded;
            }

            // Mode 2: base64 encode, then shift digits by mode + shift and letters by shift.
            auto encoded = base64::encode_into<std::string>(payload.begin(), payload.end());
            shift_digits(encoded, mode + shift);
            shift_letters(encoded, shift);

            encoded += shift_digit;                            // [shift:1]
            append_random_chars(encoded, rng, 2, "6789!^>~/"); // [random:2]
            encoded += random_char(rng, "%}[$^");              // [random:1]
            return encoded;
        }

        // Build "Sign" header value:
        //   block = [random:4][inner block][shifted fingerprint:32][shifted package:22][random:8]
        //   [digit-shifted base64(block)][shift:1][random:7]
        std::string build_sign_header_value(std::mt19937& rng) {
            std::string prefix;
            std::string suffix;
            append_random_chars(prefix, rng, 4);
            append_random_chars(suffix, rng, 8);
            const int shift = std::uniform_int_distribution<int>{1, 9}(rng);
            const auto unix_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();

            const auto prefix_digits = static_cast<int>(std::count_if(prefix.begin(), prefix.end(), is_ascii_digit));
            const auto suffix_digits = static_cast<int>(std::count_if(suffix.begin(), suffix.end(), is_ascii_digit));
            std::string fingerprint{reversed_signer_md5};
            std::string package{package_name};
            shift_letters(fingerprint, 1 + prefix_digits);
            shift_letters(package, 2 + suffix_digits);

            std::string payload = prefix + build_sign_inner_value(unix_seconds, rng); // [random:4][inner block]
            payload += fingerprint; // [shifted fingerprint:32]
            payload += package;     // [shifted package:22]
            payload += suffix;      // [random:8]

            auto encoded = base64::encode_into<std::string>(payload.begin(), payload.end());
            shift_digits(encoded, shift);

            encoded += static_cast<char>('0' + shift); // [shift:1]
            append_random_chars(encoded, rng, 7);      // [random:7]
            return encoded;
        }

        constexpr std::size_t seed_size = 8;
        constexpr std::uint64_t zero_seed_state = 0xA3B7C9D1E5F24680;

        constexpr std::array<std::uint8_t, 72> media_session_payload = {
            0x69, 0xD3, 0x71, 0x1C, 0x37, 0x2C, 0xF2, 0x15,
            0x0D, 0x68, 0xA0, 0xB9, 0x69, 0xE8, 0xC8, 0x6F,
            0x32, 0x03, 0x2D, 0x0B, 0xFF, 0x86, 0x17, 0x96,
            0x27, 0xF8, 0x7A, 0x43, 0xCB, 0x0C, 0x52, 0x00,
            0x59, 0xD9, 0x4F, 0x1B, 0xBD, 0xDA, 0x3D, 0x5B,
            0xEB, 0xE1, 0x3F, 0x66, 0x52, 0x7C, 0xDC, 0x5E,
            0x62, 0xA3, 0x90, 0xAC, 0x9A, 0x1F, 0x88, 0x7B,
            0x2E, 0x36, 0x75, 0x18, 0x03, 0x5B, 0x34, 0xEB,
            0x40, 0x62, 0x72, 0x08, 0x91, 0x80, 0x9E, 0xF0
        };

        std::string encode_media_session(std::uint64_t seed) {
            std::array<std::uint8_t, seed_size + media_session_payload.size()> packet{};
			// Convert seed to big-endian byte array
            for (std::size_t byte = 0; byte < seed_size; ++byte) {
                const auto shift = 8 * (seed_size - 1 - byte);
                packet[byte] = static_cast<std::uint8_t>(seed >> shift);
            }

            auto state = seed == 0 ? zero_seed_state : seed;
            for (std::size_t offset = 0; offset < media_session_payload.size(); offset += seed_size) {
                state ^= state << 5;
                state ^= state >> 33;
                state ^= state << 29;

				// Append XOR'ed bytes to the packet after seed bytes
                for (std::size_t byte = 0; byte < seed_size; ++byte) {
                    const auto shift = 8 * (seed_size - 1 - byte);
                    const auto mask = static_cast<std::uint8_t>(state >> shift);
                    packet[seed_size + offset + byte] = media_session_payload[offset + byte] ^ mask;
                }
            }

            auto encoded = base64::encode_into<std::string>(packet.begin(), packet.end());
            // remove base64 padding
            encoded.resize(encoded.find_last_not_of('=') + 1);
            return encoded;
        }

        std::vector<std::string> with_session_headers(std::vector<std::string> headers) {
            thread_local std::random_device random_device;
            thread_local std::mt19937 sign_rng{random_device()};
            headers.push_back("Sign: " + build_sign_header_value(sign_rng));
            const auto seed = std::uniform_int_distribution<std::uint64_t>{}(random_device);
            headers.push_back("X-Media-Session: " + encode_media_session(seed));
            return headers;
        }
    }

    ApiSession::ApiSession(std::string_view, std::string_view, std::string_view)
        : _is_verbose(false), _base_url(requests::base_url) {
        set_default_headers({
            default_user_agent_header,
           "Accept:", // No "Accept: */*" header
           "X-Codec-Profile: 2.5.163.AcjrWrdXJorJNQ.ee8cN9Ga.cOYRuIUHT0I"
        });

        // "Accept-Encoding: gzip" header, required to decode
		set_accept_encoding("gzip");
    }

    void ApiSession::set_verbose(const bool api_verbose, const bool sess_verbose) {
        _is_verbose = api_verbose;
        UrlSession::set_verbose(sess_verbose);
    }

    void ApiSession::set_base_url(const std::string& base_url) {
        _base_url = base_url;
    }

    JsonObject ApiSession::api_request(const requests::ApiPostRequest& request) const {
        try {
            std::string response = post_request(request.base_url.value_or(_base_url) + request.sub_url, request.data, request.type, with_session_headers(request.headers), request.params);
            if (_is_verbose) {
                std::cout << "POST Request: " << request.sub_url << ".Params: " << request.params.get() << ". Data: " << request.data << std::endl;
                std::cout << response << std::endl;
            }
            return parse_json(response);
        }
        catch (const JsonError& e) {
            (e);
            throw ApiError();
        }
        catch (const UrlSessionError& e) {
            (e);
            throw ApiError();
        }
    }

    JsonObject ApiSession::api_request(const requests::ApiGetRequest& request) const {
        try {
            std::string response = get_request(request.base_url.value_or(_base_url) + request.sub_url, with_session_headers(request.headers), request.params);
            if (_is_verbose) {
                std::cout << "GET Request: " << request.sub_url << ". Params: " << request.params.get() << std::endl;
                std::cout << response << std::endl;
            }
            return parse_json(response);
        }
        catch (const JsonError& e) {
            (e);
            throw ApiError();
        }
        catch (const UrlSessionError& e) {
            (e);
            throw ApiError();
        }
    }

    JsonObject ApiSession::api_request(const requests::ApiPostMultipartRequest& request) const {
        try {
            std::string response = post_multipart_request(request.base_url.value_or(_base_url) + request.sub_url, request.forms, with_session_headers(request.headers), request.params);
            if (_is_verbose) {
                std::cout << "POST (multipart) Request: " << request.sub_url << ". Params: " << request.params.get() << std::endl;
                std::cout << response << std::endl;
            }
            return parse_json(response);
        }
        catch (const JsonError& e) {
            (e);
            throw ApiError();
        }
        catch (const UrlSessionError& e) {
            (e);
            throw ApiError();
        }
    }
}
