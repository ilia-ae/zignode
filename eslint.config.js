// Flat ESLint config (eslint 9) for the Zigbee2MQTT converter + JS tools. Node CommonJS.
// Advisory in CI. SPDX-License-Identifier: MIT
const globals = require('globals');

module.exports = [
  {
    files: ['docs/zigbee2mqtt/*.js', 'tools/*.js'],
    languageOptions: {
      ecmaVersion: 2022,
      sourceType: 'commonjs',
      globals: { ...globals.node, ...globals.browser }, // check_web.js runs page JS in a vm
    },
    rules: {
      'no-unused-vars': ['warn', { argsIgnorePattern: '^_', varsIgnorePattern: '^_' }],
      'no-undef': 'error',
      eqeqeq: ['warn', 'smart'],
      'no-var': 'warn',
      'prefer-const': 'warn',
    },
  },
  {
    ignores: ['build/**', 'build.*/**', 'managed_components/**', 'dist/**', 'node_modules/**'],
  },
];
