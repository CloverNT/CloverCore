import antfu from "@antfu/eslint-config";

export default antfu({
    formatters: {
        markdown: "prettier",
    },

    stylistic: {
        indent: 4,
        quotes: "double",
        semi: true,
        braceStyle: "stroustrup",

        overrides: {
            "style/quote-props": ["warn", "as-needed"],
            "style/jsx-quotes": ["warn", "prefer-double"],
            "style/template-curly-spacing": ["warn", "never"],

            "style/object-curly-spacing": ["warn", "always"],
            "style/array-bracket-spacing": ["warn", "never"],
            "style/computed-property-spacing": ["warn", "never"],

            "style/comma-spacing": [
                "warn",
                {
                    before: false,
                    after: true,
                },
            ],

            "style/comma-dangle": [
                "warn",
                {
                    arrays: "always-multiline",
                    objects: "always-multiline",
                    imports: "always-multiline",
                    exports: "always-multiline",
                    functions: "always-multiline",
                    generics: "always-multiline",
                    tuples: "always-multiline",
                    enums: "always-multiline",
                },
            ],

            "style/member-delimiter-style": [
                "warn",
                {
                    multiline: {
                        delimiter: "semi",
                        requireLast: true,
                    },
                    singleline: {
                        delimiter: "semi",
                        requireLast: false,
                    },
                    multilineDetection: "brackets",
                },
            ],

            "style/function-paren-newline": ["warn", "consistent"],
            "style/object-curly-newline": [
                "warn",
                {
                    ObjectExpression: {
                        multiline: true,
                        consistent: true,
                    },
                    ObjectPattern: {
                        multiline: true,
                        consistent: true,
                    },
                    ImportDeclaration: {
                        multiline: true,
                        consistent: true,
                    },
                    ExportDeclaration: {
                        multiline: true,
                        consistent: true,
                    },
                },
            ],
            "style/object-property-newline": [
                "warn",
                {
                    allowAllPropertiesOnSameLine: true,
                },
            ],
            "style/array-bracket-newline": ["warn", "consistent"],
            "style/array-element-newline": ["warn", "consistent"],
            "style/implicit-arrow-linebreak": ["warn", "beside"],
            "style/nonblock-statement-body-position": ["warn", "below"],
            "style/operator-linebreak": [
                "warn",
                "before",
                {
                    overrides: {
                        "=": "after",
                    },
                },
            ],
            "style/multiline-ternary": ["warn", "always-multiline"],

            "style/dot-location": ["warn", "property"],
            "style/arrow-parens": ["warn", "as-needed"],
            "style/space-before-function-paren": [
                "warn",
                {
                    anonymous: "never",
                    named: "never",
                    asyncArrow: "always",
                },
            ],

            "style/no-multiple-empty-lines": [
                "warn",
                {
                    max: 1,
                    maxBOF: 0,
                    maxEOF: 0,
                },
            ],
            "style/no-trailing-spaces": "warn",
            "style/eol-last": ["warn", "always"],

            "style/no-mixed-operators": "off",
            "style/no-extra-parens": "warn",
        },
    },

    typescript: {
        tsconfigPath: "tsconfig.json",
        overrides: {
            "ts/consistent-type-definitions": ["warn", "interface"],
            "ts/consistent-type-imports": [
                "warn",
                {
                    prefer: "type-imports",
                    fixStyle: "separate-type-imports",
                    disallowTypeAnnotations: false,
                },
            ],
            "ts/consistent-type-assertions": [
                "warn",
                {
                    assertionStyle: "as",
                },
            ],

            "perfectionist/sort-interfaces": "off",
            "perfectionist/sort-object-types": "off",
            "perfectionist/sort-union-types": "off",
            "perfectionist/sort-intersection-types": "off",
            "perfectionist/sort-classes": "off",
            "perfectionist/sort-objects": "off",
            "perfectionist/sort-enums": [
                "warn",
                {
                    type: "alphabetical",
                },
            ],

            "ts/naming-convention": [
                "warn",
                {
                    selector: "default",
                    format: ["camelCase", "PascalCase"],
                    leadingUnderscore: "allow",
                },
                {
                    selector: "property",
                    format: null,
                },
                {
                    selector: "method",
                    format: null,
                },
                {
                    selector: "variable",
                    format: ["camelCase", "PascalCase", "UPPER_CASE"],
                    leadingUnderscore: "allow",
                },
                {
                    selector: "function",
                    format: ["camelCase", "PascalCase"],
                },
                {
                    selector: "typeLike",
                    format: ["PascalCase"],
                },
                {
                    selector: "typeParameter",
                    format: ["PascalCase"],
                },
                {
                    selector: "enumMember",
                    format: ["camelCase", "PascalCase"],
                },
            ],

            "ts/no-redeclare": "error",
        },

        overridesTypeAware: {
            "ts/no-unnecessary-type-assertion": "warn",
            "ts/non-nullable-type-assertion-style": "warn",
            "ts/no-floating-promises": "error",
            "ts/no-misused-promises": "error",
            "ts/promise-function-async": "off",
            "ts/switch-exhaustiveness-check": "off",
            "ts/strict-boolean-expressions": "off",
        },
    },

    jsonc: {
        overrides: {
            "jsonc/indent": ["warn", 4],
            "jsonc/quotes": ["warn", "double"],
            "jsonc/comma-style": ["warn", "last"],
            "jsonc/no-comments": "warn",
            // package.json and the SDK manifest use semantic ordering instead.
            "jsonc/sort-keys": [
                "warn",
                {
                    pathPattern: "^$",
                    order: { type: "asc" },
                },
            ],
        },
    },

    yaml: {
        overrides: {
            "yaml/indent": ["warn", 2],
            "yaml/quotes": [
                "warn",
                { prefer: "double" },
            ],
        },
    },

    toml: {
        overrides: {
            "toml/indent": ["warn", 2],
            "toml/quoted-keys": [
                "warn",
                { prefer: "as-needed" },
            ],
        },
    },

    test: true,

    jsdoc: true,

    imports: {
        overrides: {
            "import/no-duplicates": "off",
            "import/consistent-type-specifier-style": "off",
            "import/newline-after-import": "warn",
            "import/first": "warn",
            "perfectionist/sort-imports": "warn",
            "perfectionist/sort-named-exports": "warn",
        },
    },

    ignores: [
        "dist/**",
        "packages/protocol/src/clovernt.gen.d.ts",
        "packages/sdk/src/clovernt.gen.d.ts",
    ],
}, {
    files: ["**/*.{js,jsx,ts,tsx,cjs,mjs,cts,mts}"],

    rules: {
        "antfu/consistent-list-newline": "off",
        "antfu/consistent-chaining": "warn",
        "antfu/if-newline": "warn",
        "antfu/top-level-function": "warn",

        "prefer-arrow-callback": "warn",
        "arrow-body-style": ["warn", "as-needed"],
        "object-shorthand": "warn",
        "func-style": "off",

        "one-var": ["warn", "never"],
        "one-var-declaration-per-line": ["warn", "always"],
        "prefer-const": "error",
        "no-var": "error",

        camelcase: "warn",
        "new-cap": "warn",
        "no-underscore-dangle": "off",
        "no-shadow": "warn",

        "no-unused-vars": [
            "error",
            {
                varsIgnorePattern: "^_",
                argsIgnorePattern: "^_",
                caughtErrorsIgnorePattern: "^_",
            },
        ],
        "unused-imports/no-unused-imports": "error",
        "no-redeclare": "error",
        "no-dupe-args": "error",
        "no-dupe-class-members": "error",
        "no-dupe-else-if": "error",
        "no-dupe-keys": "error",
        "no-duplicate-case": "error",
        "no-duplicate-imports": [
            "warn",
            { allowSeparateTypeImports: true },
        ],

        "no-nested-ternary": "warn",

        "unicorn/prefer-optional-catch-binding": "warn",

        "prefer-template": "warn",
        "unicorn/prefer-string-raw": "warn",
        "unicorn/prefer-string-replace-all": "warn",
        "unicorn/prefer-string-slice": "warn",

        "unicorn/prefer-includes": "warn",
        "unicorn/no-array-reduce": "warn",
        "unicorn/no-array-push-push": "warn",
        "unicorn/no-array-reverse": "warn",
        "unicorn/prefer-array-find": "warn",
        "unicorn/prefer-array-flat": "warn",
        "unicorn/prefer-array-flat-map": "warn",
        "unicorn/prefer-array-index-of": "warn",
        "unicorn/prefer-array-some": "warn",
        "unicorn/prefer-set-has": "warn",

        "unicorn/no-for-loop": "warn",

        "no-async-promise-executor": "error",
        "no-promise-executor-return": "error",
        "prefer-promise-reject-errors": "error",
        "require-await": "warn",
        "unicorn/no-unnecessary-await": "warn",

        "no-throw-literal": "error",
        "unicorn/throw-new-error": "error",

        "regexp/no-useless-flag": "warn",
        "regexp/no-useless-quantifier": "warn",
        "regexp/prefer-character-class": "warn",
        "regexp/prefer-d": "warn",
        "regexp/prefer-plus-quantifier": "warn",
        "regexp/prefer-question-quantifier": "warn",
        "regexp/prefer-regexp-exec": "warn",
        "regexp/prefer-regexp-test": "warn",
        "regexp/prefer-w": "warn",
        "regexp/require-unicode-regexp": "off",

        "no-irregular-whitespace": "error",
        "no-misleading-character-class": "error",
        "no-control-regex": "error",

        "eslint-comments/disable-enable-pair": "error",
        "eslint-comments/no-unlimited-disable": "error",
        "eslint-comments/no-unused-disable": "error",
        "no-warning-comments": "warn",

        "unicorn/consistent-destructuring": "warn",
        "unicorn/consistent-function-scoping": "warn",
        "unicorn/explicit-length-check": "warn",
        "unicorn/no-lonely-if": "warn",
        "unicorn/no-useless-undefined": "warn",
        "unicorn/no-negated-condition": "warn",
        "unicorn/prefer-default-parameters": "warn",
        "unicorn/prefer-logical-operator-over-ternary": "warn",
        "unicorn/prefer-number-properties": "warn",
        "unicorn/prefer-structured-clone": "warn",
    },
}, {
    files: ["**/*.{ts,tsx,cts,mts}"],
    rules: {
        "no-redeclare": "off",
    },
}, {
    // Test doubles implement host interfaces: they keep promise signatures without awaiting and use the host's
    // own naming and nesting.
    files: ["tests/**"],
    rules: {
        "require-await": "off",
        camelcase: "off",
        "no-shadow": "off",
        "unicorn/consistent-function-scoping": "off",
    },
}, {
    files: ["**/*.d.ts"],
    rules: {
        "no-duplicate-imports": "off",
    },
});
