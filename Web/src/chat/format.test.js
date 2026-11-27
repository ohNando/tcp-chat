import { test } from 'node:test'
import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'

import { parseFormatting } from './format.js'

// Shared with the desktop app (App/tests/format_test.cpp).
const cases = JSON.parse(readFileSync(new URL('./format-cases.json', import.meta.url), 'utf8'))

for (const c of cases) {
  test(`formats ${JSON.stringify(c.in)}`, () => {
    assert.deepEqual(parseFormatting(c.in), c.out)
  })
}

test('the spans always add up to the original text minus markers', () => {
  const text = 'a **b** `c` https://d.org e'
  assert.equal(parseFormatting(text).map((s) => s.text).join(''), 'a b c https://d.org e')
})
