// SPDX-License-Identifier: MIT
#pragma once

#include <bit>
#include <cstdint>
#include <limits>

// Scalar subset consumed by the upstream ShaderExpression lexer and Expression
// precedence tree. No Variant registry, Object, input or callable can enter it.
class ShaderConditionValue {
public:
    enum Type { NIL, BOOL, INT };
    enum Operator {
        OP_IN, OP_EQUAL, OP_NOT_EQUAL, OP_LESS, OP_LESS_EQUAL, OP_GREATER, OP_GREATER_EQUAL,
        OP_AND, OP_OR, OP_NOT, OP_NEGATE, OP_ADD, OP_SUBTRACT, OP_MULTIPLY, OP_DIVIDE, OP_MODULE,
        OP_POWER, OP_SHIFT_LEFT, OP_SHIFT_RIGHT, OP_BIT_AND, OP_BIT_OR, OP_BIT_XOR, OP_BIT_NEGATE, OP_MAX,
    };

    ShaderConditionValue() = default;
    ShaderConditionValue(bool value) : type(BOOL), number(value) {}
    ShaderConditionValue(int64_t value) : type(INT), number(value) {}
    Type get_type() const { return type; }
    bool booleanize() const { return number != 0; }

    static ShaderConditionValue evaluate(Operator op, ShaderConditionValue a, ShaderConditionValue b) {
        switch (op) {
            case OP_AND: return a.booleanize() && b.booleanize();
            case OP_OR: return a.booleanize() || b.booleanize();
            case OP_NOT: return !a.booleanize();
            case OP_EQUAL: return a.type == b.type ? ShaderConditionValue(a.number == b.number) : ShaderConditionValue();
            case OP_NOT_EQUAL: return a.type == b.type ? ShaderConditionValue(a.number != b.number) : ShaderConditionValue();
            default: break;
        }
        if (a.type != INT) return {};
        if (op == OP_NEGATE) return from_bits(uint64_t(0) - uint64_t(a.number));
        if (op == OP_BIT_NEGATE) return ~a.number;
        if (b.type != INT) return {};
        if ((op == OP_DIVIDE || op == OP_MODULE) &&
                (b.number == 0 || (a.number == std::numeric_limits<int64_t>::min() && b.number == -1))) return {};
        if ((op == OP_SHIFT_LEFT || op == OP_SHIFT_RIGHT) && (b.number < 0 || b.number >= 64)) return {};
        switch (op) {
            case OP_LESS: return a.number < b.number;
            case OP_LESS_EQUAL: return a.number <= b.number;
            case OP_GREATER: return a.number > b.number;
            case OP_GREATER_EQUAL: return a.number >= b.number;
            case OP_ADD: return from_bits(uint64_t(a.number) + uint64_t(b.number));
            case OP_SUBTRACT: return from_bits(uint64_t(a.number) - uint64_t(b.number));
            case OP_MULTIPLY: return from_bits(uint64_t(a.number) * uint64_t(b.number));
            case OP_DIVIDE: return a.number / b.number;
            case OP_MODULE: return a.number % b.number;
            case OP_SHIFT_LEFT: return from_bits(uint64_t(a.number) << b.number);
            case OP_SHIFT_RIGHT: return a.number >> b.number;
            case OP_BIT_AND: return a.number & b.number;
            case OP_BIT_OR: return a.number | b.number;
            case OP_BIT_XOR: return a.number ^ b.number;
            default: return {};
        }
    }

private:
    static int64_t from_bits(uint64_t value) { return std::bit_cast<int64_t>(value); }
    Type type = NIL;
    int64_t number = 0;
};
