#include <sptl.h>

#include "ir.h"

typedef Sp_Hash_Table(Sp_String_View, Schwasm_Dispatcher *) Schwasm_Dispatch_Table;

static Schwasm_Dispatch_Table schwasm_dispatch_table = {0};

static inline long parse_hex_or_die(struct Schwasm *schwasm, const Splexer_Token *token) {
    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);

    long value = 0;
    for (size_t i = 0; i < token->sv.count; ++i) {
        char c = token->sv.ptr[i];
        long digit;

        if (c >= '0' && c <= '9') {
            digit = (c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = (c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = (c - 'A' + 10);
        } else {
            sp_die(1, SCHWASM_FILE_FMT " Illegal characters in hexadecimal literal\n", schwasm_file_arg(schwasm->filename, token_line));
            sp_unreachable();
        }

        if (value > (LONG_MAX - digit) / 16) {
            sp_die(1, SCHWASM_FILE_FMT " Overflow when parsing hexadecimal\n", schwasm_file_arg(schwasm->filename, token_line));
        }

        value = (value * 16) + digit;
    }

    return value;
}

static inline long parse_dec_or_die(struct Schwasm *schwasm, const Splexer_Token *token) {
    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);

    long value = 0;
    for (size_t i = 0; i < token->sv.count; ++i) {
        char c = token->sv.ptr[i];
        long digit;

        if (c >= '0' && c <= '9') {
            digit = (c - '0');
        } else {
            sp_die(1, SCHWASM_FILE_FMT " Illegal characters in decimal literal\n", schwasm_file_arg(schwasm->filename, token_line));
            sp_unreachable();
        }

        if (value > (LONG_MAX - digit) / 10) {
            sp_die(1, SCHWASM_FILE_FMT " Overflow when parsing decimal\n", schwasm_file_arg(schwasm->filename, token_line));
        }

        value = (value * 10) + digit;
    }

    return value;
}

#define schwasm_ir_expect_value_macro(__schwasm__, __token__, __value__, __query__, __deferred_flag__)       \
    switch (schwasm_expect_value((__schwasm__))) {                                                           \
        case SCHWASM_VALUE_HEX:                                                                              \
            (__value__) = parse_hex_or_die((__schwasm__), ((__token__) = schwasm_get_token((__schwasm__)))); \
            break;                                                                                           \
        case SCHWASM_VALUE_DECIMAL:                                                                          \
            (__value__) = parse_dec_or_die((__schwasm__), ((__token__) = schwasm_get_token((__schwasm__)))); \
            break;                                                                                           \
        case SCHWASM_VALUE_LABEL:                                                                            \
            (__token__) = schwasm_get_token((__schwasm__));                                                  \
            (__query__) = schwasm_depend_label((__schwasm__), (__token__)->sv);                              \
            /* TODO: requires query null check */                                                            \
            if (!(__query__)->value.defined) (__deferred_flag__) = true;                                     \
            else {                                                                                           \
                (__value__) = (__query__)->value.value;                                                      \
            }                                                                                                \
            break;                                                                                           \
    }

enum GCPU_REG {
    GCPU_REGA,
    GCPU_REGB,
    GCPU_REGX,
    GCPU_REGY,
};

static inline void ld_ex(struct Schwasm *schwasm, enum GCPU_REG reg) {
    schwasm_expect_org(schwasm);

    const Splexer_Token *token = schwasm_get_token(schwasm);
    const Splexer_Token *next = schwasm_peek_token(schwasm);

    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);
    Splexer_Token_Line next_line = splexer_token_get_line(&schwasm->lexer, next);
    if (!next || token_line.line != next_line.line) {
        sp_die(1, SCHWASM_FILE_FMT " Expected rhs\n", schwasm_file_arg(schwasm->filename, token_line));
    }

    enum Schwasm_Op op;
    long value = 0;
    bool deferred = false;
    sp_ht_node_t(&schwasm->label_table) *query = NULL;
    if (next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Pound) { // immediate addressing
        schwasm_next_token(schwasm);                                               // consume the TOK_Pound

        switch (reg) {
            case GCPU_REGA:
                op = SCHWASM_OP_LDAA_IMM;
                break;
            case GCPU_REGB:
                op = SCHWASM_OP_LDAB_IMM;
                break;
            case GCPU_REGX:
                op = SCHWASM_OP_LDX_IMM;
                break;
            case GCPU_REGY:
                op = SCHWASM_OP_LDY_IMM;
                break;
        }

        schwasm_ir_expect_value_macro(schwasm, token, value, query, deferred);
        token_line = splexer_token_get_line(&schwasm->lexer, token);

        if (deferred) {
            schwasm_create_node(schwasm, op, (uint16_t) value);
            sp_da_push(&query->value.deferred, ((struct Schwasm_Label_Defer) {.index = schwasm->nodes.count - 1, .token_line = token_line}));
        } else {
            schwasm_op_validate(schwasm, op, schwasm->addr, false, value, token_line);
            schwasm_create_node(schwasm, op, (uint16_t) value);
        }
    } else { // extended addressing
        switch (reg) {
            case GCPU_REGA:
                op = SCHWASM_OP_LDAA;
                break;
            case GCPU_REGB:
                op = SCHWASM_OP_LDAB;
                break;
            case GCPU_REGX:
                op = SCHWASM_OP_LDX;
                break;
            case GCPU_REGY:
                op = SCHWASM_OP_LDY;
                break;
        }

        schwasm_ir_expect_value_macro(schwasm, token, value, query, deferred);
        token_line = splexer_token_get_line(&schwasm->lexer, token);

        next = schwasm_peek_token(schwasm);
        next_line = splexer_token_get_line(&schwasm->lexer, next);

        if (next && next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Comma && token_line.line == next_line.line) {
            schwasm_next_token(schwasm);

            next = schwasm_next_token(schwasm);
            next_line = splexer_token_get_line(&schwasm->lexer, next);
            if (!next || next->type != SPLEXER_TOK_ID || next_line.line != token_line.line) {
                sp_die(1, SCHWASM_FILE_FMT " Expected address register for indexed addressing\n", schwasm_file_arg(schwasm->filename, token_line));
            }

            if (sp_sv_eq(&next->sv, &sp_cstr_slice("X"))) {
                switch (reg) {
                    case GCPU_REGA:
                        op = SCHWASM_OP_LDAA_X;
                        break;
                    case GCPU_REGB:
                        op = SCHWASM_OP_LDAB_X;
                        break;
                    default:
                        sp_die(1, SCHWASM_FILE_FMT " Indexed addressing not supported with 16-bit register\n", schwasm_file_arg(schwasm->filename, token_line));
                }
            } else if (sp_sv_eq(&next->sv, &sp_cstr_slice("Y"))) {
                switch (reg) {
                    case GCPU_REGA:
                        op = SCHWASM_OP_LDAA_Y;
                        break;
                    case GCPU_REGB:
                        op = SCHWASM_OP_LDAB_Y;
                        break;
                    default:
                        sp_die(1, SCHWASM_FILE_FMT " Indexed addressing not supported with 16-bit register\n", schwasm_file_arg(schwasm->filename, token_line));
                }
            } else {
                sp_die(1, SCHWASM_FILE_FMT " Unexpected address register \"" SP_SV_FMT "\"\n", schwasm_file_arg(schwasm->filename, next_line), sp_sv_arg(next->sv));
            }

            if (deferred) {
                schwasm_create_node(schwasm, op, (uint16_t) value);
                sp_da_push(&query->value.deferred, ((struct Schwasm_Label_Defer) {.index = schwasm->nodes.count - 1, .token_line = token_line}));
            } else {
                schwasm_op_validate(schwasm, op, schwasm->addr, false, value, token_line);
                schwasm_create_node(schwasm, op, (uint16_t) value);
            }
        } else {
            if (deferred) {
                schwasm_create_node(schwasm, op, (uint16_t) value);
                sp_da_push(&query->value.deferred, ((struct Schwasm_Label_Defer) {.index = schwasm->nodes.count - 1, .token_line = token_line}));
            } else {
                schwasm_op_validate(schwasm, op, schwasm->addr, false, value, token_line);
                schwasm_create_node(schwasm, op, (uint16_t) value);
            }
        }
    }
}
static inline void st_ex(struct Schwasm *schwasm, enum GCPU_REG reg) {
    schwasm_expect_org(schwasm);

    const Splexer_Token *token = schwasm_get_token(schwasm);
    const Splexer_Token *next = schwasm_peek_token(schwasm);

    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);
    Splexer_Token_Line next_line = splexer_token_get_line(&schwasm->lexer, next);
    if (!next || token_line.line != next_line.line) {
        sp_die(1, SCHWASM_FILE_FMT " Expected rhs\n", schwasm_file_arg(schwasm->filename, token_line));
    }

    enum Schwasm_Op op;
    long addr = 0;
    bool deferred = false;
    sp_ht_node_t(&schwasm->label_table) *query = NULL;

    if (next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Pound) {
        sp_die(1, SCHWASM_FILE_FMT " Unexpected immediate value; store operations cannot be performed onto immediate value\n", schwasm_file_arg(schwasm->filename, next_line));
    } else {
        switch (reg) {
            case GCPU_REGA:
                op = SCHWASM_OP_STAA;
                break;
            case GCPU_REGB:
                op = SCHWASM_OP_STAB;
                break;
            case GCPU_REGX:
            case GCPU_REGY:
                sp_unreachable();
                break;
        }

        schwasm_ir_expect_value_macro(schwasm, token, addr, query, deferred);
        token_line = splexer_token_get_line(&schwasm->lexer, token);

        next = schwasm_peek_token(schwasm);
        next_line = splexer_token_get_line(&schwasm->lexer, next);

        if (next && next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Comma && token_line.line == next_line.line) {
            schwasm_next_token(schwasm);

            next = schwasm_next_token(schwasm);
            next_line = splexer_token_get_line(&schwasm->lexer, next);
            if (!next || next->type != SPLEXER_TOK_ID || next_line.line != token_line.line) {
                sp_die(1, SCHWASM_FILE_FMT " Expected address register for indexed addressing\n", schwasm_file_arg(schwasm->filename, token_line));
            }

            if (sp_sv_eq(&next->sv, &sp_cstr_slice("X"))) {
                switch (reg) {
                    case GCPU_REGA:
                        op = SCHWASM_OP_STAA_X;
                        break;
                    case GCPU_REGB:
                        op = SCHWASM_OP_STAB_X;
                        break;
                    default:
                        sp_die(1, SCHWASM_FILE_FMT " Indexed addressing not supported with 16-bit register\n", schwasm_file_arg(schwasm->filename, token_line));
                }
            } else if (sp_sv_eq(&next->sv, &sp_cstr_slice("Y"))) {
                switch (reg) {
                    case GCPU_REGA:
                        op = SCHWASM_OP_STAA_Y;
                        break;
                    case GCPU_REGB:
                        op = SCHWASM_OP_STAB_Y;
                        break;
                    default:
                        sp_die(1, SCHWASM_FILE_FMT " Indexed addressing not supported with 16-bit register\n", schwasm_file_arg(schwasm->filename, token_line));
                }
            } else {
                sp_die(1, SCHWASM_FILE_FMT " Unexpected address register \"" SP_SV_FMT "\"\n", schwasm_file_arg(schwasm->filename, next_line), sp_sv_arg(next->sv));
            }
        }

        if (deferred) {
            schwasm_create_node(schwasm, op, (uint16_t) addr);
            sp_da_push(&query->value.deferred, ((struct Schwasm_Label_Defer) {.index = schwasm->nodes.count - 1, .token_line = token_line}));
        } else {
            schwasm_op_validate(schwasm, op, schwasm->addr, false, addr, token_line);
            schwasm_create_node(schwasm, op, (uint16_t) addr);
        }
    }
}
static inline void branch_ex(struct Schwasm *schwasm, enum Schwasm_Op op) {
    switch (op) {
        case SCHWASM_OP_BNE:
        case SCHWASM_OP_BEQ:
        case SCHWASM_OP_BN:
        case SCHWASM_OP_BP:
            break;
        default:
            sp_unreachable();
    }

    schwasm_expect_org(schwasm);

    const Splexer_Token *token = schwasm_get_token(schwasm);
    const Splexer_Token *next = schwasm_peek_token(schwasm);

    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);
    Splexer_Token_Line next_line = splexer_token_get_line(&schwasm->lexer, next);
    if (!next || token_line.line != next_line.line) {
        sp_die(1, SCHWASM_FILE_FMT " Expected rhs\n", schwasm_file_arg(schwasm->filename, token_line));
    }

    long addr = 0;
    bool deferred = false;
    sp_ht_node_t(&schwasm->label_table) *query = NULL;

    if (next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Pound) {
        sp_die(1, SCHWASM_FILE_FMT " Unexpected immediate value; branch operations require lower-order byte of addr\n", schwasm_file_arg(schwasm->filename, next_line));
    } else {
        schwasm_ir_expect_value_macro(schwasm, token, addr, query, deferred);
        token_line = splexer_token_get_line(&schwasm->lexer, token);

        if (deferred) {
            schwasm_create_node(schwasm, op, (uint16_t) addr);
            sp_da_push(&query->value.deferred, ((struct Schwasm_Label_Defer) {.index = schwasm->nodes.count - 1, .token_line = token_line}));
        } else {
            schwasm_op_validate(schwasm, op, schwasm->addr, query != NULL, addr, token_line);
            schwasm_create_node(schwasm, op, (uint16_t) addr);
        }
    }
}
enum Declare_Directive {
    DC_B,
    DS_B
};
// Preprocessor directives with a period in their identifier are tokenized as separate tokens by Splexer.
// As a downstream workaround, pointer contiguity is enforced below to disallow whitespace between DC/DS, '.', and 'B'.
static void d_ex(struct Schwasm *schwasm, enum Declare_Directive directive) {
    const Splexer_Token *prev = schwasm_get_token(schwasm);
    const Splexer_Token *token = schwasm_next_token(schwasm);

    Splexer_Token_Line prev_line = splexer_token_get_line(&schwasm->lexer, prev);
    Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, token);

    if (!token || prev_line.line != token_line.line || (token->type != SPLEXER_TOK_Operator || token->op_type != SPLEXER_OP_Period) || prev->sv.ptr + prev->sv.count != token->sv.ptr) {
        sp_die(1, SCHWASM_FILE_FMT " Failed to parse assembly directive \"" SP_SV_FMT "\"\n", schwasm_file_arg(schwasm->filename, prev_line), sp_sv_arg(prev->sv));
    }

    prev = token;
    token = schwasm_next_token(schwasm);
    prev_line = token_line;
    token_line = splexer_token_get_line(&schwasm->lexer, token);

    if (!token || prev_line.line != token_line.line || !sp_sv_eq(&sp_cstr_slice("B"), &token->sv) || prev->sv.ptr + prev->sv.count != token->sv.ptr) {
        sp_die(1, SCHWASM_FILE_FMT " Failed to parse assembly directive\n", schwasm_file_arg(schwasm->filename, prev_line));
    }

    long value = 0;
    switch (directive) {
        case DC_B:
        dc_loop:
            switch (schwasm_expect_value(schwasm)) {
                case SCHWASM_VALUE_HEX:
                    value = parse_hex_or_die(schwasm, schwasm_get_token(schwasm));
                    if (value > UINT8_MAX) {
                        token_line = splexer_token_get_line(&schwasm->lexer, schwasm_get_token(schwasm));
                        sp_die(1, SCHWASM_FILE_FMT " Value too large; ROM word size is 8-bit\n", schwasm_file_arg(schwasm->filename, token_line));
                    }
                    break;
                case SCHWASM_VALUE_DECIMAL:
                    value = parse_dec_or_die(schwasm, schwasm_get_token(schwasm));
                    if (value > UINT8_MAX) {
                        token_line = splexer_token_get_line(&schwasm->lexer, schwasm_get_token(schwasm));
                        sp_die(1, SCHWASM_FILE_FMT " Value too large; ROM word size is 8-bit\n", schwasm_file_arg(schwasm->filename, token_line));
                    }
                    break;
                case SCHWASM_VALUE_LABEL:
                    // TODO: should support rhs labels
                    token_line = splexer_token_get_line(&schwasm->lexer, (token = schwasm_get_token(schwasm)));
                    sp_die(1, SCHWASM_FILE_FMT " DC.B does not support rhs labels\n", schwasm_file_arg(schwasm->filename, token_line));
                    break;
            }
            schwasm_create_node(schwasm, SCHWASM_AD_DC, (uint16_t) value);

            const Splexer_Token *next = schwasm_peek_token(schwasm);
            Splexer_Token_Line next_line = splexer_token_get_line(&schwasm->lexer, next);
            if (next && next->type == SPLEXER_TOK_Operator && next->op_type == SPLEXER_OP_Comma && splexer_token_get_line(&schwasm->lexer, schwasm_get_token(schwasm)).line == next_line.line) {
                schwasm_next_token(schwasm);
                goto dc_loop;
            }
            break;
        case DS_B:
            switch (schwasm_expect_value(schwasm)) {
                case SCHWASM_VALUE_HEX:
                    value = parse_hex_or_die(schwasm, schwasm_get_token(schwasm));
                    break;
                case SCHWASM_VALUE_DECIMAL:
                    value = parse_dec_or_die(schwasm, schwasm_get_token(schwasm));
                    break;
                case SCHWASM_VALUE_LABEL:
                    // TODO: should support rhs labels
                    token_line = splexer_token_get_line(&schwasm->lexer, (token = schwasm_get_token(schwasm)));
                    sp_die(1, SCHWASM_FILE_FMT " DS.B does not support rhs labels\n", schwasm_file_arg(schwasm->filename, token_line));
                    break;
            }
            token_line = splexer_token_get_line(&schwasm->lexer, schwasm_get_token(schwasm));
            if (schwasm->addr < 0x1000) {
                sp_die(1, SCHWASM_FILE_FMT " Cannot reserve bytes in read-only ROM (0x%04X)\n", schwasm_file_arg(schwasm->filename, token_line), schwasm->addr);
            }
            if (schwasm->addr + value > ADDR_LEN) {
                sp_die(1, SCHWASM_FILE_FMT " Reserved address out of bounds (0x%04lX)\n", schwasm_file_arg(schwasm->filename, token_line), schwasm->addr + value);
            }
            if (value <= 0) {
                sp_die(1, SCHWASM_FILE_FMT " Cannot store 0 bytes\n", schwasm_file_arg(schwasm->filename, token_line));
            }
            schwasm_create_node(schwasm, SCHWASM_OP_UNKNOWN, (uint16_t) value);
            break;
    }
}

static void org(struct Schwasm *schwasm, void *data) {
    (void) data;
    long value = 0;
    const Splexer_Token *token;
    Splexer_Token_Line token_line;
    switch (schwasm_expect_value(schwasm)) {
        case SCHWASM_VALUE_HEX:
            value = parse_hex_or_die(schwasm, (token = schwasm_get_token(schwasm)));

            if (value > RAM_END) {
                token_line = splexer_token_get_line(&schwasm->lexer, token);
                sp_die(1, SCHWASM_FILE_FMT " Address out of bounds (0x%lX)\n", schwasm_file_arg(schwasm->filename, token_line), value);
            }
            break;
        case SCHWASM_VALUE_DECIMAL:
            value = parse_dec_or_die(schwasm, (token = schwasm_get_token(schwasm)));
            if (value > RAM_END) {
                token_line = splexer_token_get_line(&schwasm->lexer, token);
                sp_die(1, SCHWASM_FILE_FMT " Address out of bounds (%ld)\n", schwasm_file_arg(schwasm->filename, token_line), value);
            }
            break;
        case SCHWASM_VALUE_LABEL:
            token_line = splexer_token_get_line(&schwasm->lexer, (token = schwasm_get_token(schwasm)));
            sp_die(1, SCHWASM_FILE_FMT " ORG does not support rhs labels\n", schwasm_file_arg(schwasm->filename, token_line));
            break;
    }

    if (value < schwasm->addr) {
        schwasm->addr_unsorted = true;
    }
    schwasm->addr = (uint16_t) value;
    schwasm->addr_valid = true;
}
static void tab(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_TAB, 0);
}
static void tba(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_TBA, 0);
}
static void ldaa(struct Schwasm *schwasm, void *data) {
    (void) data;
    ld_ex(schwasm, GCPU_REGA);
}
static void ldab(struct Schwasm *schwasm, void *data) {
    (void) data;
    ld_ex(schwasm, GCPU_REGB);
}
static void ldx(struct Schwasm *schwasm, void *data) {
    (void) data;
    ld_ex(schwasm, GCPU_REGX);
}
static void ldy(struct Schwasm *schwasm, void *data) {
    (void) data;
    ld_ex(schwasm, GCPU_REGY);
}
static void staa(struct Schwasm *schwasm, void *data) {
    (void) data;
    st_ex(schwasm, GCPU_REGA);
}
static void stab(struct Schwasm *schwasm, void *data) {
    (void) data;
    st_ex(schwasm, GCPU_REGB);
}
static void sum_ba(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SUM_BA, 0);
}
static void sum_ab(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SUM_AB, 0);
}
static void and_ba(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_AND_BA, 0);
}
static void and_ab(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_AND_AB, 0);
}
static void or_ba(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_OR_BA, 0);
}
static void or_ab(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_OR_AB, 0);
}
static void coma(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_COMA, 0);
}
static void comb(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_COMB, 0);
}
static void shfa_l(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SHFA_L, 0);
}
static void shfa_r(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SHFA_R, 0);
}
static void shfb_l(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SHFB_L, 0);
}
static void shfb_r(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_SHFB_R, 0);
}
static void beq(struct Schwasm *schwasm, void *data) {
    (void) data;
    branch_ex(schwasm, SCHWASM_OP_BEQ);
}
static void bne(struct Schwasm *schwasm, void *data) {
    (void) data;
    branch_ex(schwasm, SCHWASM_OP_BNE);
}
static void bn(struct Schwasm *schwasm, void *data) {
    (void) data;
    branch_ex(schwasm, SCHWASM_OP_BN);
}
static void bp(struct Schwasm *schwasm, void *data) {
    (void) data;
    branch_ex(schwasm, SCHWASM_OP_BP);
}
static void inx(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_INX, 0);
}
static void iny(struct Schwasm *schwasm, void *data) {
    (void) data;
    schwasm_create_node(schwasm, SCHWASM_OP_INY, 0);
}
static void equ(struct Schwasm *schwasm, void *data) {
    if (!data) {
        // no lhs label was found
        Splexer_Token_Line token_line = splexer_token_get_line(&schwasm->lexer, schwasm_get_token(schwasm));
        sp_die(1, SCHWASM_FILE_FMT " EQU requires a label definition\n", schwasm_file_arg(schwasm->filename, token_line));
    }
    const Splexer_Token *label_token = (const Splexer_Token *) data;

    long value = 0;
    const Splexer_Token *token;
    Splexer_Token_Line token_line;
    switch (schwasm_expect_value(schwasm)) {
        case SCHWASM_VALUE_HEX:
            value = parse_hex_or_die(schwasm, (token = schwasm_get_token(schwasm)));
            break;
        case SCHWASM_VALUE_DECIMAL:
            value = parse_dec_or_die(schwasm, (token = schwasm_get_token(schwasm)));
            break;
        case SCHWASM_VALUE_LABEL:
            token_line = splexer_token_get_line(&schwasm->lexer, (token = schwasm_get_token(schwasm)));
            sp_die(1, SCHWASM_FILE_FMT " EQU does not support rhs labels\n", schwasm_file_arg(schwasm->filename, token_line));
            break;
    }

    if (!schwasm_define_label(schwasm, &label_token->sv, value)) {
        token_line = splexer_token_get_line(&schwasm->lexer, label_token);
        sp_die(1, SCHWASM_FILE_FMT " Cannot redefine label \"" SP_SV_FMT "\"\n", schwasm_file_arg(schwasm->filename, token_line), sp_sv_arg(label_token->sv));
    }
}
static void dc_b(struct Schwasm *schwasm, void *data) {
    (void) data;
    d_ex(schwasm, DC_B);
}
static void ds_b(struct Schwasm *schwasm, void *data) {
    (void) data;
    d_ex(schwasm, DS_B);
}

__attribute__((constructor)) static void schwasm_dispatch_table_constructor(void) {
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("ORG"), &org);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("TAB"), &tab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("TBA"), &tba);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("LDAA"), &ldaa);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("LDAB"), &ldab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("LDX"), &ldx);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("LDY"), &ldy);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("STAA"), &staa);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("STAB"), &stab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SUM_BA"), &sum_ba);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SUM_AB"), &sum_ab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("AND_BA"), &and_ba);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("AND_AB"), &and_ab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("OR_BA"), &or_ba);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("OR_AB"), &or_ab);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("COMA"), &coma);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("COMB"), &comb);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SHFA_L"), &shfa_l);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SHFA_R"), &shfa_r);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SHFB_L"), &shfb_l);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("SHFB_R"), &shfb_r);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("BEQ"), &beq);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("BNE"), &bne);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("BN"), &bn);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("BP"), &bp);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("INX"), &inx);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("INY"), &iny);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("DC"), &dc_b);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("DS"), &ds_b);
    sp_ht_insert(&schwasm_dispatch_table, sp_cstr_slice("EQU"), &equ);
}

__attribute__((destructor)) void schwasm_dispatcher_destructor(void) {
    sp_ht_free(&schwasm_dispatch_table);
}

Schwasm_Dispatcher *schwasm_dispatcher_get(const char *str) {
    return schwasm_dispatcher_get_sv(sp_cstr_slice(str));
}

inline Schwasm_Dispatcher *schwasm_dispatcher_get_sv(Sp_String_View sv) {
    sp_ht_node_t(&schwasm_dispatch_table) *query = NULL;

    sp_ht_get(&schwasm_dispatch_table, sv, &query);

    if (!query) {
        return NULL;
    }

    return query->value;
}
