/**
 * @file Python grammar for tree-sitter
 * @author Max Brunsfeld
 * @license MIT
 * @see {@link https://docs.python.org/3/reference/grammar.html|Python 3 grammar}
 */

// @ts-check

const { grammar, seq, choice, repeat, repeat1, optional, token, prec, alias, field, sym } =
  /** @type {typeof globalThis & import('@willbooster/web-tree-sitter/dsl').DSL} */ (globalThis);

const PREC = {
  named: -3,
  // this resolves a conflict between the usage of ':' in a lambda vs in a
  // typed parameter. In the case of a lambda, we don't allow typed parameters.
  lambda: -2,
  typed_parameter: -1,
  conditional: -1,

  parenthesized_expression: 1,
  or: 10,
  and: 11,
  not: 12,
  compare: 13,
  bitwise_or: 14,
  xor: 15,
  bitwise_and: 16,
  shift: 17,
  plus: 18,
  times: 19,
  unary: 20,
  power: 21,
  await: 22,
  call: 23,
};

const SEMICOLON = ';';

// The scanner reads brackets. `mergeableExternals` takes only named tokens, so aliases keep the usual node types.
const OPEN_PAREN = alias(sym('_open_paren'), '(');
const CLOSE_PAREN = alias(sym('_close_paren'), ')');
const OPEN_BRACKET = alias(sym('_open_bracket'), '[');
const CLOSE_BRACKET = alias(sym('_close_bracket'), ']');
const OPEN_BRACE = alias(sym('_open_brace'), '{');
const CLOSE_BRACE = alias(sym('_close_brace'), '}');

// oxlint-disable-next-line unicorn/prefer-module -- This package is CommonJS, so tree-sitter loads grammar.js as CommonJS.
module.exports = grammar({
  name: 'python',

  extras: ($) => [$.comment, /[ \t\f\uFEFF\u2060\u200B]/, sym('line_continuation'), sym('_line_break')],

  conflicts: ($) => [
    [$.with_item, $._star_list],
    [$.match_statement, $.primary_expression],
  ],

  supertypes: ($) => [$._simple_statement, $._compound_statement, $.expression, $.primary_expression, $.parameter],

  externals: () => [
    sym('_newline'),
    sym('_indent'),
    sym('_dedent'),
    sym('string_start'),
    sym('_string_content'),
    sym('escape_interpolation'),
    sym('string_end'),

    sym('comment'),

    sym('_open_paren'),
    sym('_close_paren'),
    sym('_open_bracket'),
    sym('_close_bracket'),
    sym('_open_brace'),
    sym('_close_brace'),
    'except',
    sym('_format_specifier_content'),
    sym('_line_break'),
    sym('line_continuation'),
  ],

  // Listing the layout tokens as well would shrink the Wasm by another 10 KB, but the scanner relies on their validity: it
  // tells the end of a statement from a line break after a bracket that error recovery left open by `_newline`, and reads
  // past a run of comments, once for each of them, where `_indent` or `_dedent` is valid.
  mergeableExternals: () => [
    sym('string_start'),
    sym('_open_paren'),
    sym('_close_paren'),
    sym('_open_bracket'),
    sym('_close_bracket'),
    sym('_open_brace'),
    sym('_close_brace'),
  ],

  inline: ($) => [$._simple_statement, $._compound_statement, $.keyword_identifier],

  reserved: {
    global: () => [
      // https://docs.python.org/3/reference/lexical_analysis.html#keywords
      'False',
      'await',
      'else',
      'import',
      'pass',
      'None',
      'break',
      'except',
      'in',
      'raise',
      'True',
      'class',
      'finally',
      'is',
      'return',
      'and',
      'continue',
      'for',
      'lambda',
      'try',
      'as',
      'def',
      'from',
      'nonlocal',
      'while',
      'assert',
      'del',
      'global',
      'not',
      'with',
      'async',
      'elif',
      'if',
      'or',
      'yield',
    ],
  },

  word: ($) => $.identifier,

  rules: {
    module: ($) => repeat($._statement),

    _statement: ($) => choice($._simple_statements, $._compound_statement),

    _simple_statements: ($) => seq(sep1($._simple_statement, SEMICOLON), optional(SEMICOLON), sym('_newline')),

    _simple_statement: ($) =>
      choice(
        $.import_statement,
        $.lazy_import_statement,
        $.import_from_statement,
        $.assert_statement,
        $.expression_statement,
        $.return_statement,
        $.delete_statement,
        $.raise_statement,
        $.pass_statement,
        $.break_statement,
        $.continue_statement,
        $.global_statement,
        $.nonlocal_statement,
        $.type_alias_statement
      ),

    import_statement: ($) => seq('import', $._import_list),

    lazy_import_statement: ($) => seq('lazy', choice($.import_statement, $.import_from_statement)),

    import_prefix: () => repeat1('.'),

    relative_import: ($) => seq($.import_prefix, optional($.dotted_name)),

    import_from_statement: ($) =>
      seq(
        'from',
        field('module_name', choice($.relative_import, $.dotted_name)),
        'import',
        choice($.wildcard_import, $._import_list, seq(OPEN_PAREN, $._import_list, CLOSE_PAREN))
      ),

    _import_list: ($) => seq(commaSep1(field('name', choice($.dotted_name, $.aliased_import))), optional(',')),

    aliased_import: ($) => seq(field('name', $.dotted_name), 'as', field('alias', $.identifier)),

    wildcard_import: () => '*',

    assert_statement: ($) => seq('assert', commaSep1($.expression)),

    expression_statement: ($) => choice($._expressions, $.assignment, $.augmented_assignment, $.yield),

    named_expression: ($) =>
      prec(PREC.named, seq(field('name', $._named_expression_lhs), ':=', field('value', $.expression))),

    _named_expression_lhs: ($) => choice($.identifier, $.keyword_identifier),

    return_statement: ($) => seq('return', optional($._expressions)),

    delete_statement: ($) => seq('del', $._expressions),

    _expressions: ($) => choice($.expression, $.expression_list),

    raise_statement: ($) => seq('raise', optional($.expression), optional(seq('from', field('cause', $.expression)))),

    pass_statement: () => prec.left('pass'),
    break_statement: () => prec.left('break'),
    continue_statement: () => prec.left('continue'),

    _compound_statement: ($) =>
      choice(
        $.if_statement,
        $.for_statement,
        $.while_statement,
        $.try_statement,
        $.with_statement,
        $.function_definition,
        $.class_definition,
        $.decorated_definition,
        $.match_statement
      ),

    if_statement: ($) =>
      seq(
        'if',
        field('condition', $.expression),
        ':',
        field('consequence', $._suite),
        repeat(field('alternative', $.elif_clause)),
        optional(field('alternative', $.else_clause))
      ),

    elif_clause: ($) => seq('elif', field('condition', $.expression), ':', field('consequence', $._suite)),

    else_clause: ($) => seq('else', ':', field('body', $._suite)),

    match_statement: ($) =>
      seq('match', field('subject', $._expressions), ':', field('body', alias($._match_block, $.block))),

    _match_block: ($) =>
      choice(seq(sym('_indent'), repeat(field('alternative', $.case_clause)), sym('_dedent')), sym('_newline')),

    case_clause: ($) =>
      seq('case', $._case_patterns, optional(field('guard', $.if_clause)), ':', field('consequence', $._suite)),

    for_statement: ($) => seq(optional('async'), $._for_statement),

    _for_statement: ($) =>
      seq(
        'for',
        field('left', $._targets),
        'in',
        field('right', $._expressions),
        ':',
        field('body', $._suite),
        field('alternative', optional($.else_clause))
      ),

    while_statement: ($) =>
      seq(
        'while',
        field('condition', $.expression),
        ':',
        field('body', $._suite),
        optional(field('alternative', $.else_clause))
      ),

    try_statement: ($) =>
      seq(
        'try',
        ':',
        field('body', $._suite),
        repeat($.except_clause),
        optional($.else_clause),
        optional($.finally_clause)
      ),

    except_clause: ($) => seq('except', optional(token(prec(1, '*'))), optional($._except_match), ':', $._suite),

    _except_match: ($) =>
      seq(
        field('value', $._expressions),
        optional(seq('as', field('alias', choice($.identifier, $.keyword_identifier))))
      ),

    finally_clause: ($) => seq('finally', ':', $._suite),

    with_statement: ($) => seq(optional('async'), $._with_statement),

    _with_statement: ($) => seq('with', $.with_clause, ':', field('body', $._suite)),

    with_clause: ($) =>
      choice(
        seq(commaSep1($.with_item), optional(',')),
        seq(OPEN_PAREN, commaSep1($.with_item), optional(','), CLOSE_PAREN)
      ),

    with_item: ($) =>
      prec.dynamic(1, seq(field('value', $.expression), optional(seq('as', field('target', $.expression))))),

    function_definition: ($) => seq(optional('async'), $._function_definition),

    _function_definition: ($) =>
      seq(
        'def',
        $._definition_name,
        field('parameters', $.parameters),
        optional(seq('->', field('return_type', $.type))),
        ':',
        field('body', $._suite)
      ),

    parameters: ($) => seq(OPEN_PAREN, optional($._parameters), CLOSE_PAREN),

    lambda_parameters: ($) => $._parameters,

    list_splat: ($) => seq('*', $.expression),

    dictionary_splat: ($) => seq('**', $.expression),

    global_statement: ($) => seq('global', commaSep1($.identifier)),

    nonlocal_statement: ($) => seq('nonlocal', commaSep1($.identifier)),

    type_alias_statement: ($) => seq('type', $._definition_name, '=', field('value', $.type)),

    _definition_name: ($) => seq(field('name', $.identifier), field('type_parameters', optional($.type_parameters))),

    class_definition: ($) =>
      seq('class', $._definition_name, field('superclasses', optional($.argument_list)), ':', field('body', $._suite)),

    type_parameters: ($) => seq(OPEN_BRACKET, commaSep1($.type_parameter), optional(','), CLOSE_BRACKET),

    type_parameter: ($) =>
      seq(
        optional(choice('*', '**')),
        field('name', choice($.identifier, $.keyword_identifier)),
        optional(seq(':', field('bound', $.type))),
        optional(seq('=', field('default', $._type_or_unpacking)))
      ),

    _type_or_unpacking: ($) => choice($.type, $.list_splat),

    argument_list: ($) => seq(OPEN_PAREN, optional(seq(commaSep1($._argument), optional(','))), CLOSE_PAREN),

    _argument: ($) => choice($.expression, $.list_splat, $.dictionary_splat, $.keyword_argument),

    decorated_definition: ($) =>
      seq(repeat1($.decorator), field('definition', choice($.class_definition, $.function_definition))),

    decorator: ($) => seq('@', $.expression, sym('_newline')),

    _suite: ($) => choice(alias($._simple_statements, $.block), $.block),

    block: ($) => seq(sym('_indent'), repeat1($._statement), sym('_dedent')),

    expression_list: ($) => $._star_list,

    _star_list: ($) => seq(choice($.expression, $.list_splat), ',', optional($._collection_elements)),

    dotted_name: ($) => prec(1, sep1($.identifier, '.')),

    case_pattern: ($) => prec(1, choice($.as_pattern, $._simple_pattern)),

    _simple_pattern: ($) =>
      prec(
        1,
        choice(
          $.class_pattern,
          $.splat_pattern,
          $.union_pattern,
          $.list_pattern,
          $.parenthesized_pattern,
          $.tuple_pattern,
          $.dict_pattern,
          $.string,
          $.concatenated_string,
          $.true,
          $.false,
          $.none,
          $._real_number,
          $.complex_pattern,
          $.dotted_name,
          '_'
        )
      ),

    as_pattern: ($) => seq($.case_pattern, 'as', field('alias', $.identifier)),

    union_pattern: ($) => prec.right(seq($._simple_pattern, repeat1(prec.left(seq('|', $._simple_pattern))))),

    list_pattern: ($) => seq(OPEN_BRACKET, optional($._case_patterns), CLOSE_BRACKET),

    _case_patterns: ($) => seq(commaSep1($.case_pattern), optional(',')),

    parenthesized_pattern: ($) => seq(OPEN_PAREN, $.case_pattern, CLOSE_PAREN),

    tuple_pattern: ($) => seq(OPEN_PAREN, optional(seq($.case_pattern, ',', optional($._case_patterns))), CLOSE_PAREN),

    dict_pattern: ($) => seq(OPEN_BRACE, optional($._dict_pattern_items), CLOSE_BRACE),

    _dict_pattern_items: ($) => seq(commaSep1(choice($._key_value_pattern, $.splat_pattern)), optional(',')),

    _key_value_pattern: ($) => seq(field('key', $._simple_pattern), ':', field('value', $.case_pattern)),

    keyword_pattern: ($) => seq(field('name', $.identifier), '=', field('value', $.case_pattern)),

    splat_pattern: ($) => prec(1, seq(choice('*', '**'), choice($.identifier, '_'))),

    class_pattern: ($) =>
      seq(
        $.dotted_name,
        OPEN_PAREN,
        optional(seq(commaSep1(choice($.case_pattern, $.keyword_pattern)), optional(','))),
        CLOSE_PAREN
      ),

    complex_pattern: ($) => prec(1, seq($._real_number, choice('+', '-'), choice($.integer, $.float))),

    _real_number: ($) => seq(optional(choice('-', '+')), choice($.integer, $.float)),

    _parameters: ($) => seq(commaSep1($.parameter), optional(',')),

    parameter: ($) =>
      choice(
        $.identifier,
        $.typed_parameter,
        $.default_parameter,
        $.typed_default_parameter,
        $.list_splat_pattern,
        $.keyword_separator,
        $.positional_separator,
        $.dictionary_splat_pattern
      ),

    default_parameter: ($) => seq(field('name', $.identifier), '=', field('value', $.expression)),

    typed_default_parameter: ($) =>
      prec(
        PREC.typed_parameter,
        seq(field('name', $.identifier), ':', field('type', $.type), '=', field('value', $.expression))
      ),

    list_splat_pattern: ($) => seq('*', $.identifier),

    dictionary_splat_pattern: ($) => seq('**', $.identifier),

    expression: ($) =>
      choice(
        $.comparison_operator,
        $.not_operator,
        $.boolean_operator,
        $.lambda,
        $.primary_expression,
        $.conditional_expression,
        $.named_expression
      ),

    primary_expression: ($) =>
      choice(
        $.await,
        $.binary_operator,
        $.identifier,
        $.keyword_identifier,
        $.string,
        $.concatenated_string,
        $.integer,
        $.float,
        $.true,
        $.false,
        $.none,
        $.unary_operator,
        $.attribute,
        $.subscript,
        $.call,
        $.list,
        $.list_comprehension,
        $.dictionary,
        $.dictionary_comprehension,
        $.set,
        $.set_comprehension,
        $.tuple,
        $.parenthesized_expression,
        $.generator_expression,
        $.ellipsis
      ),

    not_operator: ($) => prec(PREC.not, seq('not', field('argument', $.expression))),

    boolean_operator: ($) =>
      choice(
        prec.left(PREC.and, seq(field('left', $.expression), field('operator', 'and'), field('right', $.expression))),
        prec.left(PREC.or, seq(field('left', $.expression), field('operator', 'or'), field('right', $.expression)))
      ),

    binary_operator: ($) => {
      /** @type {[import('@willbooster/web-tree-sitter/dsl').DSL['prec']['left' | 'right'], string, number][]} */
      const table = [
        [prec.left, '+', PREC.plus],
        [prec.left, '-', PREC.plus],
        [prec.left, '*', PREC.times],
        [prec.left, '@', PREC.times],
        [prec.left, '/', PREC.times],
        [prec.left, '%', PREC.times],
        [prec.left, '//', PREC.times],
        [prec.right, '**', PREC.power],
        [prec.left, '|', PREC.bitwise_or],
        [prec.left, '&', PREC.bitwise_and],
        [prec.left, '^', PREC.xor],
        [prec.left, '<<', PREC.shift],
        [prec.left, '>>', PREC.shift],
      ];

      return choice(
        ...table.map(([fn, operator, precedence]) =>
          fn(
            precedence,
            seq(field('left', $.primary_expression), field('operator', operator), field('right', $.primary_expression))
          )
        )
      );
    },

    unary_operator: ($) =>
      prec(PREC.unary, seq(field('operator', choice('+', '-', '~')), field('argument', $.primary_expression))),

    _not_in: () => seq('not', 'in'),

    _is_not: () => seq('is', 'not'),

    comparison_operator: ($) =>
      prec.left(
        PREC.compare,
        seq(
          field('operands', $.primary_expression),
          repeat1(
            seq(
              field(
                'operators',
                choice(
                  '<',
                  '<=',
                  '==',
                  '!=',
                  '>=',
                  '>',
                  'in',
                  alias($._not_in, 'not in'),
                  'is',
                  alias($._is_not, 'is not')
                )
              ),
              field('operands', $.primary_expression)
            )
          )
        )
      ),

    lambda: ($) =>
      prec(
        PREC.lambda,
        seq('lambda', field('parameters', optional($.lambda_parameters)), ':', field('body', $.expression))
      ),

    assignment: ($) =>
      seq(
        field('left', $._expressions),
        choice(
          seq('=', field('right', $._right_hand_side)),
          seq(':', field('type', $.type), optional(seq('=', field('right', $._right_hand_side))))
        )
      ),

    _targets: ($) => choice($.primary_expression, alias($._target_list, $.expression_list)),

    _target_list: ($) => seq($._target, ',', optional(seq(commaSep1($._target), optional(',')))),

    _target: ($) => choice($.primary_expression, alias($._splat_target, $.list_splat)),

    _splat_target: ($) => seq('*', $.primary_expression),

    augmented_assignment: ($) =>
      seq(
        field('left', $._expressions),
        field('operator', choice('+=', '-=', '*=', '/=', '@=', '//=', '%=', '**=', '>>=', '<<=', '&=', '^=', '|=')),
        field('right', $._right_hand_side)
      ),

    _right_hand_side: ($) => choice($._expressions, $.yield, $.assignment),

    yield: ($) => prec.right(seq('yield', choice(seq('from', $.expression), optional($._expressions)))),

    attribute: ($) =>
      prec(PREC.call, seq(field('object', $.primary_expression), '.', field('attribute', $.identifier))),

    subscript: ($) =>
      prec(PREC.call, seq(field('value', $.primary_expression), OPEN_BRACKET, $._subscripts, CLOSE_BRACKET)),

    _subscripts: ($) => seq(commaSep1(field('subscript', choice($.expression, $.list_splat, $.slice))), optional(',')),

    slice: ($) => seq(optional($.expression), ':', optional($.expression), optional(seq(':', optional($.expression)))),

    ellipsis: () => '...',

    call: ($) =>
      prec(
        PREC.call,
        seq(
          field('function', $.primary_expression),
          field('arguments', choice($.generator_expression, $.argument_list))
        )
      ),

    typed_parameter: ($) =>
      prec(
        PREC.typed_parameter,
        choice(
          seq(field('name', choice($.identifier, $.dictionary_splat_pattern)), ':', field('type', $.type)),
          seq(field('name', $.list_splat_pattern), ':', field('type', $._type_or_unpacking))
        )
      ),

    type: ($) => $.expression,

    keyword_argument: ($) =>
      seq(field('name', choice($.identifier, $.keyword_identifier)), '=', field('value', $.expression)),

    list: ($) => seq(OPEN_BRACKET, optional($._collection_elements), CLOSE_BRACKET),

    set: ($) => seq(OPEN_BRACE, $._collection_elements, CLOSE_BRACE),

    tuple: ($) => seq(OPEN_PAREN, optional($._star_list), CLOSE_PAREN),

    dictionary: ($) =>
      seq(OPEN_BRACE, optional(seq(commaSep1(choice($.pair, $.dictionary_splat)), optional(','))), CLOSE_BRACE),

    pair: ($) => seq(field('key', $.expression), ':', field('value', $.expression)),

    list_comprehension: ($) =>
      seq(OPEN_BRACKET, field('body', choice($.expression, $.list_splat)), $._comprehension_clauses, CLOSE_BRACKET),

    dictionary_comprehension: ($) =>
      seq(OPEN_BRACE, field('body', choice($.pair, $.dictionary_splat)), $._comprehension_clauses, CLOSE_BRACE),

    set_comprehension: ($) =>
      seq(OPEN_BRACE, field('body', choice($.expression, $.list_splat)), $._comprehension_clauses, CLOSE_BRACE),

    generator_expression: ($) =>
      seq(OPEN_PAREN, field('body', choice($.expression, $.list_splat)), $._comprehension_clauses, CLOSE_PAREN),

    _comprehension_clauses: ($) => seq($.for_in_clause, repeat(choice($.for_in_clause, $.if_clause))),

    parenthesized_expression: ($) =>
      prec(PREC.parenthesized_expression, seq(OPEN_PAREN, choice($.expression, $.yield), CLOSE_PAREN)),

    _collection_elements: ($) => seq(commaSep1(choice($.expression, $.list_splat)), optional(',')),

    for_in_clause: ($) =>
      prec.left(seq(optional('async'), 'for', field('left', $._targets), 'in', field('right', $.expression))),

    if_clause: ($) => seq('if', $.expression),

    conditional_expression: ($) =>
      prec.right(PREC.conditional, seq($.expression, 'if', $.expression, 'else', $.expression)),

    concatenated_string: ($) => seq($.string, repeat1($.string)),

    string: ($) => seq(sym('string_start'), repeat(choice($.interpolation, $.string_content)), sym('string_end')),

    string_content: ($) =>
      prec.right(
        repeat1(choice(sym('escape_interpolation'), $.escape_sequence, $._not_escape_sequence, sym('_string_content')))
      ),

    interpolation: ($) =>
      seq(
        OPEN_BRACE,
        field('expression', $._f_expression),
        optional('='),
        optional(field('type_conversion', $.type_conversion)),
        optional(field('format_specifier', $.format_specifier)),
        CLOSE_BRACE
      ),

    _f_expression: ($) => choice($._expressions, $.yield),

    escape_sequence: () =>
      token.immediate(
        prec(
          1,
          seq(
            '\\',
            choice(
              /u[a-fA-F\d]{4}/,
              /U[a-fA-F\d]{8}/,
              /x[a-fA-F\d]{2}/,
              /[0-7]{1,3}/,
              /\r\n?|\n/,
              /['"abfrntv\\]/,
              /N\{[^}]+\}/
            )
          )
        )
      ),

    _not_escape_sequence: () => token.immediate('\\'),

    format_specifier: ($) =>
      seq(
        token(prec(1, ':')),
        repeat(choice(sym('_format_specifier_content'), alias($.interpolation, sym('format_expression'))))
      ),

    type_conversion: () => /![a-z]/,

    integer: () =>
      token(
        choice(
          seq(choice('0x', '0X'), repeat1(/_?[A-Fa-f0-9]+/)),
          seq(choice('0o', '0O'), repeat1(/_?[0-7]+/)),
          seq(choice('0b', '0B'), repeat1(/_?[0-1]+/)),
          seq(repeat1(/[0-9]+_?/), optional(/[jJ]/))
        )
      ),

    float: () => {
      const digits = repeat1(/[0-9]+_?/);
      // oxlint-disable-next-line no-useless-escape -- The pattern stays as upstream wrote it, so that src/grammar.json stays identical to upstream's.
      const exponent = seq(/[eE][\+-]?/, digits);

      return token(
        seq(
          choice(
            seq(digits, '.', optional(digits), optional(exponent)),
            seq(optional(digits), '.', digits, optional(exponent)),
            seq(digits, exponent)
          ),
          optional(/[jJ]/)
        )
      );
    },

    // Like CPython's tokenizer, takes every non-ASCII character without checking its Unicode properties, except the
    // layout characters in `extras`.
    identifier: () =>
      /[A-Za-z_\u0080-\u200A\u200C-\u205F\u2061-\uFEFE\uFF00-\u{10FFFF}][0-9A-Za-z_\u0080-\u200A\u200C-\u205F\u2061-\uFEFE\uFF00-\u{10FFFF}]*/u,

    keyword_identifier: ($) => alias(choice('type', 'match', 'lazy'), $.identifier),

    true: () => 'True',
    false: () => 'False',
    none: () => 'None',

    await: ($) => prec(PREC.await, seq('await', $.primary_expression)),

    comment: () => token(seq('#', /[^\r\n]*/)),

    positional_separator: () => '/',
    keyword_separator: () => '*',
  },
});

// Keeps upstream's `PREC` export for grammars that extend this one. `Object.assign` adds the property without declaring
// a second export, which the type checker rejects next to the export assignment above.
// oxlint-disable-next-line unicorn/prefer-module -- This package is CommonJS, so tree-sitter loads grammar.js as CommonJS.
Object.assign(module.exports, { PREC });

/**
 * @param {import('@willbooster/web-tree-sitter/dsl').RuleOrLiteral} rule
 *
 * @returns {import('@willbooster/web-tree-sitter/dsl').SeqRule}
 */
function commaSep1(rule) {
  return sep1(rule, ',');
}

/**
 * @param {import('@willbooster/web-tree-sitter/dsl').RuleOrLiteral} rule
 *
 * @param {import('@willbooster/web-tree-sitter/dsl').RuleOrLiteral} separator
 *
 * @returns {import('@willbooster/web-tree-sitter/dsl').SeqRule}
 */
function sep1(rule, separator) {
  return seq(rule, repeat(seq(separator, rule)));
}
