// code-gauge-allow-file fileNcss -- Splitting the scanner would scatter its shared lexical state across translation units.
#include "tree_sitter/array.h"
#include "tree_sitter/parser.h"

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum TokenType {
    NEWLINE,
    INDENT,
    DEDENT,
    STRING_START,
    STRING_CONTENT,
    ESCAPE_INTERPOLATION,
    STRING_END,
    COMMENT,
    OPEN_PAREN,
    CLOSE_PAREN,
    OPEN_BRACKET,
    CLOSE_BRACKET,
    OPEN_BRACE,
    CLOSE_BRACE,
    EXCEPT,
    FORMAT_SPECIFIER_CONTENT,
    LINE_BREAK,
    LINE_CONTINUATION,
};

typedef enum {
    SingleQuote = 1 << 0,
    Raw = 1 << 1,
    Format = 1 << 2,
    Triple = 1 << 3,
    Bytes = 1 << 4,
} Flags;

typedef struct {
    char flags;
} Delimiter;

static inline bool is_format(Delimiter delimiter) { return delimiter.flags & Format; }

static inline bool is_raw(Delimiter delimiter) { return delimiter.flags & Raw; }

static inline bool is_triple(Delimiter delimiter) { return delimiter.flags & Triple; }

static inline bool is_bytes(Delimiter delimiter) { return delimiter.flags & Bytes; }

static inline int32_t end_character(Delimiter delimiter) {
    return (delimiter.flags & SingleQuote) ? '\'' : '"';
}

enum {
    INDENT_DELTA_PREFIX = UINT8_MAX - 3, LARGE_INDENT_DELTA = 3 << 8,
    STATE_INTERPOLATED_STRING = 1u << 0, STATE_COMMENT_ONLY = 1u << 1, STATE_LINE_BREAK_READY = 1u << 2,
    STATE_CONTINUED_LINE_START = 1u << 3, STATE_CONTINUATION_READY = 1u << 4, STATE_HAS_PENDING_DEDENTS = 1u << 5,
    STATE_HAS_BRACKET_DEPTH = 1u << 6, STATE_EXTENDED_HEADER = 1u << 7,
    STATE_HAS_CODE_INDENT = 1u << 8, STATE_HAS_LINE_START_COLUMN = 1u << 9,
    STATE_WIDE_LINE_START_COLUMN = 1u << 10, STATE_HAS_DELIMITERS = 1u << 11,
    STATE_WIDE_PENDING_DEDENTS = 1u << 12, STATE_WIDE_CODE_INDENT = 1u << 13,
    TAB_WIDTH = 8,
    // The limit of CPython's tokenizer
    MAX_BRACKET_DEPTH = 200, BRACKETS_PER_BYTE = 4, MAX_UNCLOSED_BRACKETS = 16,
};

typedef struct {
    Array(uint16_t) indents;
    Array(Delimiter) delimiters;
    bool inside_interpolated_string, comment_only, line_break_ready, continued_line_start, continuation_ready;
    // Without `code_indent`, each line of a run of comments would scan the rest of the run again.
    bool knows_code_indent;
    uint16_t pending_dedents, code_indent;
    uint32_t line_start_column;
    uint8_t bracket_depth, brackets[MAX_BRACKET_DEPTH / BRACKETS_PER_BYTE];
} Scanner;

static inline void advance(TSLexer *lexer) { lexer->advance(lexer, false); }

static inline void skip(TSLexer *lexer) { lexer->advance(lexer, true); }

static inline bool at_eof(const TSLexer *lexer) { return lexer->lookahead == 0 && lexer->eof(lexer); }

static inline bool is_layout_extra(int32_t character) {
    return character >= 0x200B && (character == 0x200B || character == 0x2060 || character == 0xFEFF);
}

static bool is_physical_line_start(Scanner *scanner, TSLexer *lexer, uint32_t leading_columns);
static bool scan_ignored_line_breaks(Scanner *scanner, TSLexer *lexer);
static bool scan_line_continuation(Scanner *scanner, TSLexer *lexer);
static bool blank_lines_precede_continuation(TSLexer *lexer);
static bool advance_continuation(TSLexer *lexer, bool *line_feed);
static void skip_layout(TSLexer *lexer);
static bool is_layout(int32_t character);
static bool skip_line_ending(TSLexer *lexer);
static bool scan_format_specifier(TSLexer *lexer, bool multiline);
static bool emit_bracket(Scanner *scanner, TSLexer *lexer, enum TokenType symbol);
static bool scan_bracket(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols);
static void open_bracket(Scanner *scanner, unsigned kind);
static bool close_bracket(Scanner *scanner, unsigned kind);
static void truncate_brackets(Scanner *scanner, unsigned depth);
static uint16_t count_dedents(Scanner *scanner, uint16_t indent);
static size_t write_compact_u16(char *buffer, size_t size, uint16_t value);
static size_t write_compact_u32(char *buffer, size_t size, uint32_t value);
static unsigned serialize_indents(Scanner *scanner, char *buffer, size_t size);
static size_t bracket_bytes(const Scanner *scanner);
static size_t deserialize_context(Scanner *scanner, const char *buffer, unsigned length);
static uint16_t read_compact_u16(const char *buffer, unsigned length, size_t *size, bool wide);
static uint32_t read_compact_u32(const char *buffer, unsigned length, size_t *size, bool wide);
static size_t deserialize_delimiters(Scanner *scanner, const char *buffer, unsigned length, size_t size);
static void deserialize_indents(Scanner *scanner, const char *buffer, unsigned length, size_t size);

bool tree_sitter_python_external_scanner_scan(void *payload, TSLexer *lexer, const bool *valid_symbols) {
    Scanner *scanner = (Scanner *)payload;

    bool error_recovery_mode = valid_symbols[STRING_CONTENT] && valid_symbols[INDENT];

    if (valid_symbols[FORMAT_SPECIFIER_CONTENT] && !error_recovery_mode) {
        bool multiline = scanner->delimiters.size > 0 && is_triple(*array_back(&scanner->delimiters));
        if (!multiline && (lexer->lookahead == '\n' || lexer->lookahead == '\r')) {
            return false;
        }
        if (scan_format_specifier(lexer, multiline)) {
            return true;
        }
    }

    while (scanner->pending_dedents > 0) {
        scanner->pending_dedents--;
        array_pop(&scanner->indents);
        if (valid_symbols[DEDENT]) {
            lexer->mark_end(lexer);
            lexer->result_symbol = DEDENT;
            return true;
        }
    }

    if ((scanner->line_break_ready || scanner->continuation_ready) && valid_symbols[LINE_BREAK] &&
        scan_ignored_line_breaks(scanner, lexer)) {
        return true;
    }

    if (scanner->continuation_ready && valid_symbols[LINE_CONTINUATION] && scan_line_continuation(scanner, lexer)) {
        return true;
    }

    bool advanced_once = false;
    if (valid_symbols[ESCAPE_INTERPOLATION] && scanner->delimiters.size > 0 &&
        (lexer->lookahead == '{' || lexer->lookahead == '}') && !error_recovery_mode) {
        Delimiter delimiter = *array_back(&scanner->delimiters);
        if (is_format(delimiter)) {
            lexer->mark_end(lexer);
            bool is_left_brace = lexer->lookahead == '{';
            advance(lexer);
            advanced_once = true;
            if ((lexer->lookahead == '{' && is_left_brace) || (lexer->lookahead == '}' && !is_left_brace)) {
                advance(lexer);
                lexer->mark_end(lexer);
                lexer->result_symbol = ESCAPE_INTERPOLATION;
                return true;
            }
            enum TokenType symbol = is_left_brace ? OPEN_BRACE : CLOSE_BRACE;
            if (valid_symbols[symbol]) {
                return emit_bracket(scanner, lexer, symbol);
            }
            return false;
        }
    }

    if (valid_symbols[STRING_CONTENT] && scanner->delimiters.size > 0 && !error_recovery_mode) {
        Delimiter delimiter = *array_back(&scanner->delimiters);
        int32_t end_char = end_character(delimiter);
        bool has_content = advanced_once;
        while (lexer->lookahead) {
            if ((advanced_once || lexer->lookahead == '{' || lexer->lookahead == '}') && is_format(delimiter)) {
                lexer->mark_end(lexer);
                lexer->result_symbol = STRING_CONTENT;
                return has_content;
            }
            if (lexer->lookahead == '\\') {
                if (is_raw(delimiter)) {
                    advance(lexer);
                    if (lexer->lookahead == end_char || lexer->lookahead == '\\') {
                        advance(lexer);
                    } else if (lexer->lookahead == '\r') {
                        advance(lexer);
                        if (lexer->lookahead == '\n') {
                            advance(lexer);
                        }
                    } else if (lexer->lookahead == '\n') {
                        advance(lexer);
                    }
                    has_content = true;
                    continue;
                }
                if (is_bytes(delimiter)) {
                    lexer->mark_end(lexer);
                    advance(lexer);
                    if (lexer->lookahead == 'N' || lexer->lookahead == 'u' || lexer->lookahead == 'U') {
                        // In bytes string, \N{...}, \uXXXX and \UXXXXXXXX are
                        // not escape sequences
                        // https://docs.python.org/3/reference/lexical_analysis.html#string-and-bytes-literals
                        advance(lexer);
                    } else {
                        lexer->result_symbol = STRING_CONTENT;
                        return has_content;
                    }
                } else {
                    lexer->mark_end(lexer);
                    lexer->result_symbol = STRING_CONTENT;
                    return has_content;
                }
            } else if (lexer->lookahead == end_char) {
                if (is_triple(delimiter)) {
                    lexer->mark_end(lexer);
                    advance(lexer);
                    if (lexer->lookahead == end_char) {
                        advance(lexer);
                        if (lexer->lookahead == end_char) {
                            if (has_content) {
                                lexer->result_symbol = STRING_CONTENT;
                            } else {
                                advance(lexer);
                                lexer->mark_end(lexer);
                                array_pop(&scanner->delimiters);
                                lexer->result_symbol = STRING_END;
                                scanner->inside_interpolated_string = false;
                            }
                            return true;
                        }
                        lexer->mark_end(lexer);
                        lexer->result_symbol = STRING_CONTENT;
                        return true;
                    }
                    lexer->mark_end(lexer);
                    lexer->result_symbol = STRING_CONTENT;
                    return true;
                }
                if (has_content) {
                    lexer->result_symbol = STRING_CONTENT;
                } else {
                    advance(lexer);
                    array_pop(&scanner->delimiters);
                    lexer->result_symbol = STRING_END;
                    scanner->inside_interpolated_string = false;
                }
                lexer->mark_end(lexer);
                return true;

            } else if ((lexer->lookahead == '\n' || lexer->lookahead == '\r') && !is_triple(delimiter)) {
                return false;
            }
            advance(lexer);
            has_content = true;
        }
    }

    bool at_line_start = scanner->bracket_depth == 0 && !scanner->comment_only && !valid_symbols[NEWLINE] && !valid_symbols[INDENT] &&
                         !valid_symbols[DEDENT] && (lexer->lookahead == '\n' || lexer->lookahead == '\r') &&
                         is_physical_line_start(scanner, lexer, 0);
    if (valid_symbols[LINE_BREAK] && !valid_symbols[NEWLINE] && !valid_symbols[INDENT] && !valid_symbols[DEDENT] &&
        !valid_symbols[STRING_CONTENT] && (scanner->bracket_depth > 0 || scanner->comment_only || (at_line_start && scanner->indents.size == 1)) &&
        scan_ignored_line_breaks(scanner, lexer)) {
        return true;
    }

    lexer->mark_end(lexer);
    bool found_end_of_line = false;
    bool consumed_newline = false;
    bool found_line_continuation = false;
    bool leading_continuation = false;
    bool continuation_starts_line = false;
    uint32_t leading_columns = 0;
    bool ignore_newline = at_line_start || scanner->bracket_depth > 0 || scanner->comment_only;
    uint16_t indent_length = 0;
    int32_t first_comment_indent_length = -1;
    for (;;) {
        if (lexer->lookahead == '\n' || lexer->lookahead == '\r') {
            if (!consumed_newline && !found_line_continuation && !ignore_newline && !valid_symbols[NEWLINE]) {
                ignore_newline |= is_physical_line_start(scanner, lexer, leading_columns);
            }
            found_end_of_line = true;
            indent_length = 0;
            skip_line_ending(lexer);
            consumed_newline = true;
        } else if (lexer->lookahead == ' ') {
            if (!consumed_newline && !found_line_continuation) leading_columns++;
            indent_length++;
            skip(lexer);
        } else if (lexer->lookahead == '\f') {
            if (!consumed_newline && !found_line_continuation) leading_columns++;
            indent_length = 0;
            skip(lexer);
        } else if (lexer->lookahead == '\t') {
            if (!consumed_newline && !found_line_continuation) leading_columns++;
            indent_length += TAB_WIDTH - indent_length % TAB_WIDTH;
            skip(lexer);
        } else if (is_layout_extra(lexer->lookahead)) {
            if (!consumed_newline && !found_line_continuation) leading_columns++;
            skip(lexer);
        } else if (lexer->lookahead == '#' && scanner->bracket_depth == 0 && !consumed_newline && !found_line_continuation &&
                   !valid_symbols[NEWLINE] && valid_symbols[COMMENT] && is_physical_line_start(scanner, lexer, leading_columns)) {
            while (lexer->lookahead && lexer->lookahead != '\n' && lexer->lookahead != '\r') {
                advance(lexer);
            }
            lexer->mark_end(lexer);
            lexer->result_symbol = COMMENT;
            scanner->comment_only = true;
            return true;
        } else if (lexer->lookahead == '#' && (valid_symbols[INDENT] || valid_symbols[DEDENT] ||
                                               valid_symbols[NEWLINE] || valid_symbols[EXCEPT])) {
            if (!found_end_of_line) {
                if (found_line_continuation) {
                    break;
                }
                return false;
            }
            if (first_comment_indent_length == -1) {
                first_comment_indent_length = (int32_t)indent_length;
            }
            if (scanner->knows_code_indent) {
                indent_length = scanner->code_indent;
                break;
            }
            while (lexer->lookahead && lexer->lookahead != '\n' && lexer->lookahead != '\r') {
                skip(lexer);
            }
            if (lexer->lookahead) {
                skip_line_ending(lexer);
            }
            indent_length = 0;
        } else if (lexer->lookahead == '\\') {
            // Error recovery needs no indentation, and reading on would scan the rest of a run again for each line.
            if (error_recovery_mode && (consumed_newline || found_line_continuation)) {
                break;
            }
            if (!consumed_newline && !found_line_continuation) {
                leading_continuation = true;
                continuation_starts_line = is_physical_line_start(scanner, lexer, leading_columns);
            }
            skip(lexer);
            if (lexer->lookahead == '\n' || lexer->lookahead == '\r') {
                skip_line_ending(lexer);
                found_line_continuation = true;
            } else if (at_eof(lexer)) {
                found_end_of_line = true;
                break;
            } else if (consumed_newline || found_line_continuation) {
                break;
            } else {
                return false;
            }
        } else if (at_eof(lexer)) {
            indent_length = 0;
            found_end_of_line = true;
            break;
        } else {
            break;
        }
    }

    scanner->knows_code_indent = first_comment_indent_length != -1 && !error_recovery_mode;
    scanner->code_indent = scanner->knows_code_indent ? indent_length : 0;
    uint16_t dedent_indent = first_comment_indent_length > indent_length ? (uint16_t)first_comment_indent_length : indent_length;
    if (found_end_of_line) {
        if (scanner->indents.size > 0) {
            uint16_t current_indent_length = *array_back(&scanner->indents);

            if (valid_symbols[INDENT] && !error_recovery_mode && indent_length > current_indent_length) {
                array_push(&scanner->indents, indent_length);
                scanner->comment_only = false;
                scanner->line_break_ready = consumed_newline;
                lexer->result_symbol = INDENT;
                return true;
            }

            if (valid_symbols[DEDENT] && !error_recovery_mode && indent_length < current_indent_length && !scanner->inside_interpolated_string &&

                // Wait to create a dedent token until we've consumed any
                // comments
                // whose indentation matches the current block.
                first_comment_indent_length < (int32_t)current_indent_length) {
                array_pop(&scanner->indents);
                truncate_brackets(scanner, 0);
                scanner->comment_only = false;
                scanner->pending_dedents = count_dedents(scanner, dedent_indent);
                scanner->line_break_ready = consumed_newline;
                lexer->result_symbol = DEDENT;
                return true;
            }
        }

        if (valid_symbols[NEWLINE] && (!error_recovery_mode || consumed_newline)) {
            scanner->comment_only = false;
            if (first_comment_indent_length < (int32_t)*array_back(&scanner->indents)) {
                scanner->pending_dedents = count_dedents(scanner, dedent_indent);
            }
            scanner->line_break_ready = consumed_newline;
            lexer->result_symbol = NEWLINE;
            return true;
        }
    }

    if (found_line_continuation && leading_continuation && valid_symbols[LINE_BREAK]) {
        scanner->continuation_ready = true;
        scanner->continued_line_start = !continuation_starts_line;
        lexer->result_symbol = LINE_BREAK;
        return true;
    }

    if (consumed_newline && ignore_newline && valid_symbols[LINE_BREAK]) {
        scanner->comment_only = false;
        if (scanner->bracket_depth == 0 && !scanner->inside_interpolated_string) {
            scanner->pending_dedents = count_dedents(scanner, dedent_indent);
        }
        scanner->line_break_ready = true;
        lexer->result_symbol = LINE_BREAK;
        return true;
    }

    if (consumed_newline) {
        return false;
    }

    if (scan_bracket(scanner, lexer, valid_symbols)) {
        return true;
    }

    if (first_comment_indent_length == -1 && valid_symbols[STRING_START]) {
        Delimiter delimiter = {0};

        bool has_flags = false;
        while (lexer->lookahead) {
            uint32_t lower = (uint32_t)lexer->lookahead | 32u;
            if (lower == 'f' || lower == 't') {
                delimiter.flags |= Format;
            } else if (lower == 'r') {
                delimiter.flags |= Raw;
            } else if (lower == 'b') {
                delimiter.flags |= Bytes;
            } else if (lower != 'u') {
                break;
            }
            has_flags = true;
            advance(lexer);
        }

        int32_t quote = lexer->lookahead;
        if (quote == '\'' || quote == '"') {
            if (quote == '\'') {
                delimiter.flags |= SingleQuote;
            }
            advance(lexer);
            lexer->mark_end(lexer);
            if (lexer->lookahead == quote) {
                advance(lexer);
                if (lexer->lookahead == quote) {
                    advance(lexer);
                    lexer->mark_end(lexer);
                    delimiter.flags |= Triple;
                }
            }
            array_push(&scanner->delimiters, delimiter);
            lexer->result_symbol = STRING_START;
            scanner->inside_interpolated_string = is_format(delimiter);
            return true;
        }
        if (has_flags) {
            return false;
        }
    }

    return false;
}

static bool is_physical_line_start(Scanner *scanner, TSLexer *lexer, uint32_t leading_columns) {
    return !scanner->continued_line_start && lexer->get_column(lexer) == scanner->line_start_column + leading_columns;
}

static bool scan_ignored_line_breaks(Scanner *scanner, TSLexer *lexer) {
    bool found_newline = false;
    for (;;) {
        skip_layout(lexer);
        if (lexer->lookahead != '\n' && lexer->lookahead != '\r') {
            break;
        }
        bool line_feed = skip_line_ending(lexer);
        lexer->mark_end(lexer);
        scanner->line_start_column = line_feed ? 0 : lexer->get_column(lexer);
        found_newline = true;
    }
    if (!found_newline) {
        return false;
    }
    if (lexer->lookahead != '#') {
        scanner->knows_code_indent = false;
        scanner->code_indent = 0;
    }
    scanner->line_break_ready = false;
    scanner->continued_line_start = false;
    scanner->comment_only = false;
    lexer->result_symbol = LINE_BREAK;
    return true;
}

static bool scan_line_continuation(Scanner *scanner, TSLexer *lexer) {
    skip_layout(lexer);
    bool line_feed;
    if (!advance_continuation(lexer, &line_feed)) {
        return false;
    }
    lexer->mark_end(lexer);
    lexer->result_symbol = LINE_CONTINUATION;
    scanner->line_start_column = line_feed ? 0 : lexer->get_column(lexer);
    // Without this lookahead, each line of a run of continuations and blank lines would scan the rest of the run again.
    scanner->continuation_ready = blank_lines_precede_continuation(lexer);
    return true;
}

// `skip` would move the start of the token that `mark_end` has already ended.
static bool blank_lines_precede_continuation(TSLexer *lexer) {
    while (is_layout(lexer->lookahead) || lexer->lookahead == '\n' || lexer->lookahead == '\r') {
        advance(lexer);
    }
    bool line_feed;
    return advance_continuation(lexer, &line_feed);
}

static bool advance_continuation(TSLexer *lexer, bool *line_feed) {
    if (lexer->lookahead != '\\') {
        return false;
    }
    advance(lexer);
    if (lexer->lookahead != '\n' && lexer->lookahead != '\r') {
        return false;
    }
    bool carriage_return = lexer->lookahead == '\r';
    *line_feed = !carriage_return;
    advance(lexer);
    if (carriage_return && lexer->lookahead == '\n') {
        advance(lexer);
        *line_feed = true;
    }
    return !at_eof(lexer);
}

static void skip_layout(TSLexer *lexer) {
    while (is_layout(lexer->lookahead)) {
        skip(lexer);
    }
}

static bool is_layout(int32_t character) {
    return character == ' ' || character == '\t' || character == '\f' || is_layout_extra(character);
}

static bool skip_line_ending(TSLexer *lexer) {
    bool carriage_return = lexer->lookahead == '\r';
    bool line_feed = !carriage_return;
    skip(lexer);
    if (carriage_return && lexer->lookahead == '\n') {
        skip(lexer);
        line_feed = true;
    }
    return line_feed;
}

static uint16_t count_dedents(Scanner *scanner, uint16_t indent) {
    uint16_t count = 0;
    for (uint32_t index = scanner->indents.size; index > 1 && *array_get(&scanner->indents, index - 1) > indent; index--) {
        count++;
    }
    return count;
}

static bool scan_format_specifier(TSLexer *lexer, bool multiline) {
    while (multiline && lexer->lookahead == '\n') {
        skip(lexer);
    }
    bool has_content = false;
    while (!at_eof(lexer) && lexer->lookahead != '{' && lexer->lookahead != '}' && lexer->lookahead != '\n' &&
           (multiline || lexer->lookahead != '\r')) {
        bool escape = !multiline && lexer->lookahead == '\\';
        advance(lexer);
        has_content = true;
        bool carriage_return = escape && lexer->lookahead == '\r';
        if (escape && (carriage_return || lexer->lookahead == '\n' || lexer->lookahead == '\\')) {
            advance(lexer);
        }
        if (carriage_return && lexer->lookahead == '\n') {
            advance(lexer);
        }
    }
    if (has_content) {
        lexer->mark_end(lexer);
        lexer->result_symbol = FORMAT_SPECIFIER_CONTENT;
    }
    return has_content;
}

static bool scan_bracket(Scanner *scanner, TSLexer *lexer, const bool *valid_symbols) {
    enum TokenType symbol;
    switch (lexer->lookahead) {
        case '(': symbol = OPEN_PAREN; break;
        case ')': symbol = CLOSE_PAREN; break;
        case '[': symbol = OPEN_BRACKET; break;
        case ']': symbol = CLOSE_BRACKET; break;
        case '{': symbol = OPEN_BRACE; break;
        case '}': symbol = CLOSE_BRACE; break;
        default: return false;
    }
    if (!valid_symbols[symbol]) {
        return false;
    }
    advance(lexer);
    return emit_bracket(scanner, lexer, symbol);
}

static bool emit_bracket(Scanner *scanner, TSLexer *lexer, enum TokenType symbol) {
    unsigned kind = (unsigned)(symbol - OPEN_PAREN) / 2;
    if (symbol == OPEN_PAREN || symbol == OPEN_BRACKET || symbol == OPEN_BRACE) {
        open_bracket(scanner, kind);
    } else if (!close_bracket(scanner, kind)) {
        return false;
    }
    lexer->mark_end(lexer);
    lexer->result_symbol = symbol;
    return true;
}

static void open_bracket(Scanner *scanner, unsigned kind) {
    if (scanner->bracket_depth == MAX_BRACKET_DEPTH) {
        return;
    }
    scanner->brackets[scanner->bracket_depth / BRACKETS_PER_BYTE] |=
        (uint8_t)(kind << (scanner->bracket_depth % BRACKETS_PER_BYTE * 2));
    scanner->bracket_depth++;
}

// Merged parse states accept every closing bracket, and error recovery leaves unclosed brackets level by level to reach
// one that it closes. Without the limit, that takes quadratic time.
static bool close_bracket(Scanner *scanner, unsigned kind) {
    unsigned depth = scanner->bracket_depth;
    for (unsigned unclosed = 0; depth > 0 && unclosed <= MAX_UNCLOSED_BRACKETS; depth--, unclosed++) {
        if ((scanner->brackets[(depth - 1) / BRACKETS_PER_BYTE] >> ((depth - 1) % BRACKETS_PER_BYTE * 2) & 3u) == kind) {
            truncate_brackets(scanner, depth - 1);
            return true;
        }
    }
    return false;
}

static void truncate_brackets(Scanner *scanner, unsigned depth) {
    unsigned byte = depth / BRACKETS_PER_BYTE;
    scanner->brackets[byte] &= (uint8_t)((1u << (depth % BRACKETS_PER_BYTE * 2)) - 1);
    memset(&scanner->brackets[byte + 1], 0, sizeof(scanner->brackets) - byte - 1);
    scanner->bracket_depth = (uint8_t)depth;
}

unsigned tree_sitter_python_external_scanner_serialize(void *payload, char *buffer) {
    Scanner *scanner = (Scanner *)payload;
    size_t delimiter_count = scanner->delimiters.size > UINT8_MAX ? UINT8_MAX : scanner->delimiters.size;
    uint16_t header = (uint16_t)(
        ((unsigned)scanner->inside_interpolated_string * STATE_INTERPOLATED_STRING) |
        ((unsigned)scanner->comment_only * STATE_COMMENT_ONLY) |
        ((unsigned)scanner->line_break_ready * STATE_LINE_BREAK_READY) |
        ((unsigned)scanner->continued_line_start * STATE_CONTINUED_LINE_START) |
        ((unsigned)scanner->continuation_ready * STATE_CONTINUATION_READY) |
        ((unsigned)(scanner->pending_dedents != 0) * STATE_HAS_PENDING_DEDENTS) |
        ((unsigned)(scanner->pending_dedents > UINT8_MAX) * STATE_WIDE_PENDING_DEDENTS) |
        ((unsigned)(scanner->bracket_depth != 0) * STATE_HAS_BRACKET_DEPTH) |
        ((unsigned)scanner->knows_code_indent * STATE_HAS_CODE_INDENT) |
        ((unsigned)(scanner->code_indent > UINT8_MAX) * STATE_WIDE_CODE_INDENT) |
        ((unsigned)(scanner->line_start_column != 0) * STATE_HAS_LINE_START_COLUMN) |
        ((unsigned)(scanner->line_start_column > UINT8_MAX) * STATE_WIDE_LINE_START_COLUMN) |
        ((unsigned)(delimiter_count != 0) * STATE_HAS_DELIMITERS));
    if (header == 0 && scanner->indents.size <= 1) return 0;

    size_t size = 0;
    buffer[size++] = (char)((header & 0x7fu) | (header > 0x7fu ? STATE_EXTENDED_HEADER : 0u));
    if (header > 0x7fu) buffer[size++] = (char)(header >> 8);
    if (scanner->pending_dedents) size = write_compact_u16(buffer, size, scanner->pending_dedents);
    if (scanner->knows_code_indent) size = write_compact_u16(buffer, size, scanner->code_indent);
    if (scanner->bracket_depth) {
        buffer[size++] = (char)scanner->bracket_depth;
        memcpy(&buffer[size], scanner->brackets, bracket_bytes(scanner));
        size += bracket_bytes(scanner);
    }
    if (scanner->line_start_column) size = write_compact_u32(buffer, size, scanner->line_start_column);
    if (delimiter_count > 0) {
        buffer[size++] = (char)delimiter_count;
        memcpy(&buffer[size], scanner->delimiters.contents, delimiter_count);
        size += delimiter_count;
    }
    return serialize_indents(scanner, buffer, size);
}

static size_t write_compact_u16(char *buffer, size_t size, uint16_t value) {
    buffer[size++] = (char)value;
    if (value > UINT8_MAX) buffer[size++] = (char)(value >> 8);
    return size;
}

static size_t write_compact_u32(char *buffer, size_t size, uint32_t value) {
    buffer[size++] = (char)value;
    if (value > UINT8_MAX) {
        buffer[size++] = (char)(value >> 8);
        buffer[size++] = (char)(value >> 16);
        buffer[size++] = (char)(value >> 24);
    }
    return size;
}

static unsigned serialize_indents(Scanner *scanner, char *buffer, size_t size) {
    uint16_t previous = 0;
    for (uint32_t index = 1; index < scanner->indents.size; index++) {
        uint16_t indent = *array_get(&scanner->indents, index);
        uint32_t value = indent - previous - 1;
        size_t bytes = value < INDENT_DELTA_PREFIX ? 1 : value < LARGE_INDENT_DELTA ? 2 : 3;
        if (size + bytes > TREE_SITTER_SERIALIZATION_BUFFER_SIZE) break;
        previous = indent;
        if (bytes == 1) {
            buffer[size++] = (char)value;
            continue;
        }
        buffer[size++] = bytes == 2 ? (char)(INDENT_DELTA_PREFIX + (value >> 8)) : (char)UINT8_MAX;
        buffer[size++] = (char)value;
        if (bytes == 3) buffer[size++] = (char)(value >> 8);
    }
    return (unsigned)size;
}

void tree_sitter_python_external_scanner_deserialize(void *payload, const char *buffer, unsigned length) {
    Scanner *scanner = (Scanner *)payload;
    scanner->delimiters.size = 0;
    scanner->indents.size = 1;
    scanner->indents.contents[0] = 0;
    memset(&scanner->inside_interpolated_string, 0, sizeof(*scanner) - offsetof(Scanner, inside_interpolated_string));
    if (length == 0) return;

    size_t size = deserialize_context(scanner, buffer, length);
    deserialize_indents(scanner, buffer, length, size);
    if (scanner->pending_dedents >= scanner->indents.size) {
        scanner->pending_dedents = (uint16_t)(scanner->indents.size - 1);
    }
}

static size_t bracket_bytes(const Scanner *scanner) {
    return (scanner->bracket_depth + BRACKETS_PER_BYTE - 1u) / BRACKETS_PER_BYTE;
}

static size_t deserialize_context(Scanner *scanner, const char *buffer, unsigned length) {
    uint16_t header = (uint8_t)buffer[0];
    size_t size = 1;
    if (header & STATE_EXTENDED_HEADER) {
        if (length < 2) return length;
        header = (uint16_t)((header & ~STATE_EXTENDED_HEADER) | ((uint16_t)(uint8_t)buffer[1] << 8));
        size = 2;
    }
    scanner->inside_interpolated_string = (header & STATE_INTERPOLATED_STRING) != 0;
    scanner->comment_only = (header & STATE_COMMENT_ONLY) != 0;
    scanner->line_break_ready = (header & STATE_LINE_BREAK_READY) != 0;
    scanner->continued_line_start = (header & STATE_CONTINUED_LINE_START) != 0;
    scanner->continuation_ready = (header & STATE_CONTINUATION_READY) != 0;
    if (header & STATE_HAS_PENDING_DEDENTS) {
        scanner->pending_dedents = read_compact_u16(buffer, length, &size, (header & STATE_WIDE_PENDING_DEDENTS) != 0);
    }
    if (header & STATE_HAS_CODE_INDENT) {
        scanner->knows_code_indent = true;
        scanner->code_indent = read_compact_u16(buffer, length, &size, (header & STATE_WIDE_CODE_INDENT) != 0);
    }
    if (header & STATE_HAS_BRACKET_DEPTH) {
        scanner->bracket_depth = (uint8_t)buffer[size++];
        memcpy(scanner->brackets, &buffer[size], bracket_bytes(scanner));
        size += bracket_bytes(scanner);
    }
    if (header & STATE_HAS_LINE_START_COLUMN) {
        scanner->line_start_column = read_compact_u32(buffer, length, &size, (header & STATE_WIDE_LINE_START_COLUMN) != 0);
    }
    return (header & STATE_HAS_DELIMITERS) ? deserialize_delimiters(scanner, buffer, length, size) : size;
}

static uint16_t read_compact_u16(const char *buffer, unsigned length, size_t *size, bool wide) {
    if (*size + (wide ? 2 : 1) > length) {
        *size = length;
        return 0;
    }
    uint16_t value = (uint8_t)buffer[(*size)++];
    if (wide) value |= (uint16_t)((uint8_t)buffer[(*size)++] << 8);
    return value;
}

static uint32_t read_compact_u32(const char *buffer, unsigned length, size_t *size, bool wide) {
    if (*size + (wide ? 4 : 1) > length) {
        *size = length;
        return 0;
    }
    uint32_t value = (uint8_t)buffer[(*size)++];
    if (wide) {
        value |= ((uint32_t)(uint8_t)buffer[*size] << 8) | ((uint32_t)(uint8_t)buffer[*size + 1] << 16) |
                 ((uint32_t)(uint8_t)buffer[*size + 2] << 24);
        *size += 3;
    }
    return value;
}

static size_t deserialize_delimiters(Scanner *scanner, const char *buffer, unsigned length, size_t size) {
    if (size >= length) return length;
    size_t count = (uint8_t)buffer[size++];
    if (count > length - size) count = length - size;
    if (count > 0) {
        array_reserve(&scanner->delimiters, (uint32_t)count);
        scanner->delimiters.size = (uint32_t)count;
        memcpy(scanner->delimiters.contents, &buffer[size], count);
        size += count;
    }
    return size;
}

static void deserialize_indents(Scanner *scanner, const char *buffer, unsigned length, size_t size) {
    uint32_t indent = 0;
    while (size < length) {
        uint8_t prefix = (uint8_t)buffer[size++];
        uint32_t value = prefix;
        if (prefix >= INDENT_DELTA_PREFIX) {
            if (size + (prefix == UINT8_MAX ? 2 : 1) > length) {
                break;
            }
            value = (uint8_t)buffer[size++];
            uint32_t high = prefix == UINT8_MAX ? (uint8_t)buffer[size++] : prefix - INDENT_DELTA_PREFIX;
            value |= high << 8;
        }
        indent += value + 1;
        if (indent > UINT16_MAX) {
            break;
        }
        array_push(&scanner->indents, (uint16_t)indent);
    }
}

void *tree_sitter_python_external_scanner_create(void) {
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
    _Static_assert(sizeof(Delimiter) == sizeof(char), "");
    _Static_assert(2 + 2 + 4 + 4 + 1 + UINT8_MAX <= TREE_SITTER_SERIALIZATION_BUFFER_SIZE, "");
#else
    assert(sizeof(Delimiter) == sizeof(char));
#endif
    Scanner *scanner = ts_calloc(1, sizeof(Scanner));
    array_init(&scanner->indents);
    array_init(&scanner->delimiters);
    array_reserve(&scanner->indents, 16);
    tree_sitter_python_external_scanner_deserialize(scanner, NULL, 0);
    return scanner;
}

void tree_sitter_python_external_scanner_destroy(void *payload) {
    Scanner *scanner = (Scanner *)payload;
    array_delete(&scanner->indents);
    array_delete(&scanner->delimiters);
    ts_free(scanner);
}
