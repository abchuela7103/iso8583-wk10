#include "iso8583_parser.hpp"

#include <cctype>
#include <cstdint>

namespace payment_gateway {

namespace {

std::size_t parse_decimal_prefix(const std::string& wire,
                                 std::size_t& offset,
                                 std::size_t digits) {
    std::string prefix = Iso8583Parser::parse_fixed(wire, offset, digits);
    std::size_t value = 0;

    for (char ch : prefix) {
        if (ch < '0' || ch > '9') {
            throw ParseError("Non-digit character in variable length prefix");
        }
        value = value * 10 + static_cast<std::size_t>(ch - '0');
    }

    return value;
}

std::string parse_var_field(const std::string& wire,
                            std::size_t& offset,
                            std::size_t prefix_digits,
                            std::size_t maximum) {
    std::size_t declared_length = parse_decimal_prefix(wire, offset, prefix_digits);

    if (declared_length > maximum) {
        throw ParseError("Declared field length exceeds maximum");
    }

    return Iso8583Parser::parse_fixed(wire, offset, declared_length);
}

std::uint64_t decode_hex_bitmap_half(const std::string& hex16) {
    if (hex16.size() != 16) {
        throw ParseError("Bitmap half must be 16 hex characters");
    }

    std::uint64_t bits = 0;
    for (char ch : hex16) {
        bits <<= 4;
        if (ch >= '0' && ch <= '9') {
            bits |= static_cast<std::uint64_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            bits |= static_cast<std::uint64_t>(10 + (ch - 'a'));
        } else if (ch >= 'A' && ch <= 'F') {
            bits |= static_cast<std::uint64_t>(10 + (ch - 'A'));
        } else {
            throw ParseError("Invalid hex character in bitmap");
        }
    }
    return bits;
}

void apply_bitmap_half(std::uint64_t bits,
                       std::size_t base_de,
                       Iso8583Parser::PresenceMap& presence) {
    // Bits are numbered MSB first: bit 0 (0x8000000000000000ULL) corresponds
    // to offset 0 within this 64-bit half (DE = base_de + i).
    for (std::size_t i = 0; i < 64; ++i) {
        std::size_t shift = 63 - i;
        bool is_set = ((bits >> shift) & 1ULL) != 0ULL;
        std::size_t de = base_de + i;
        if (is_set && de >= 2 && de <= 128) {
            presence[de] = true;
        }
    }
}

} // namespace

Iso8583Parser::FieldTable Iso8583Parser::nibss_fields() {
    FieldTable table{};

    // NIBSS POS Interface v1.16 supported Data Elements:
    // 2, 3, 4, 7, 11, 12, 13, 14, 18, 22, 25, 32, 35, 37, 39, 41, 42, 49, 55, 123
    table[2]   = {FieldFormat::llvar,  19};
    table[3]   = {FieldFormat::fixed,   6};
    table[4]   = {FieldFormat::fixed,  12};
    table[7]   = {FieldFormat::fixed,  10};
    table[11]  = {FieldFormat::fixed,   6};
    table[12]  = {FieldFormat::fixed,   6};
    table[13]  = {FieldFormat::fixed,   4};
    table[14]  = {FieldFormat::fixed,   4};
    table[18]  = {FieldFormat::fixed,   4};
    table[22]  = {FieldFormat::fixed,   3};
    table[25]  = {FieldFormat::fixed,   2};
    table[32]  = {FieldFormat::llvar,  11};
    table[35]  = {FieldFormat::llvar,  37};
    table[37]  = {FieldFormat::fixed,  12};
    table[39]  = {FieldFormat::fixed,   2};
    table[41]  = {FieldFormat::fixed,   8};
    table[42]  = {FieldFormat::fixed,  15};
    table[49]  = {FieldFormat::fixed,   3};
    table[55]  = {FieldFormat::lllvar, 999}; // Opaque EMV data
    table[123] = {FieldFormat::lllvar, 999};

    return table;
}

Iso8583Parser::Iso8583Parser(FieldTable fields) : fields_(fields) {}

std::string Iso8583Parser::parse_fixed(const std::string& wire,
                                       std::size_t& offset,
                                       std::size_t length) {
    if (offset > wire.size() || length > wire.size() - offset) {
        throw ParseError("Insufficient bytes for FIXED field");
    }

    std::string value = wire.substr(offset, length);
    offset += length;
    return value;
}

std::string Iso8583Parser::parse_llvar(const std::string& wire,
                                       std::size_t& offset,
                                       std::size_t maximum) {
    return parse_var_field(wire, offset, 2, maximum);
}

std::string Iso8583Parser::parse_lllvar(const std::string& wire,
                                        std::size_t& offset,
                                        std::size_t maximum) {
    return parse_var_field(wire, offset, 3, maximum);
}

Iso8583Parser::PresenceMap Iso8583Parser::parse_bitmaps(const std::string& wire,
                                                        std::size_t& offset) {
    PresenceMap presence{};
    presence[1] = false; // DE1 is the secondary bitmap indicator, not a field

    std::string primary_hex = parse_fixed(wire, offset, 16);
    std::uint64_t primary_bits = decode_hex_bitmap_half(primary_hex);

    bool has_secondary = ((primary_bits >> 63) & 1ULL) != 0ULL;
    apply_bitmap_half(primary_bits, 1, presence);
    presence[1] = false;

    if (has_secondary) {
        std::string secondary_hex = parse_fixed(wire, offset, 16);
        std::uint64_t secondary_bits = decode_hex_bitmap_half(secondary_hex);
        apply_bitmap_half(secondary_bits, 65, presence);
    }

    return presence;
}

ParsedMessage Iso8583Parser::parse(const std::string& payload) const {
    std::size_t offset = 0;
    ParsedMessage msg{};

    // 1. 4-byte MTI
    msg.mti = parse_fixed(payload, offset, 4);

    // 2. Primary and optional secondary bitmaps
    PresenceMap presence = parse_bitmaps(payload, offset);

    // 3. Fields in ascending Data Element order (DE 2 .. 128)
    for (std::size_t de = 2; de <= 128; ++de) {
        if (!presence[de]) {
            continue;
        }

        const FieldSpec& spec = fields_[de];
        if (spec.format == FieldFormat::unused) {
            throw ParseError("Encountered unconfigured Data Element");
        }

        std::string field_value;
        switch (spec.format) {
            case FieldFormat::fixed:
                field_value = parse_fixed(payload, offset, spec.maximum);
                break;
            case FieldFormat::llvar:
                field_value = parse_llvar(payload, offset, spec.maximum);
                break;
            case FieldFormat::lllvar:
                field_value = parse_lllvar(payload, offset, spec.maximum);
                break;
            case FieldFormat::unused:
                throw ParseError("Encountered unused Data Element");
        }

        msg.present[de] = true;
        msg.fields[de] = std::move(field_value);
    }

    // 4. Reject extra trailing bytes
    if (offset != payload.size()) {
        throw ParseError("Unexpected trailing bytes in ISO 8583 payload");
    }

    return msg;
}

} // namespace payment_gateway