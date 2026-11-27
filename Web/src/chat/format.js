// Light message formatting: **bold**, *italic* or _italic_, `code` and
// http(s) links. Never HTML: the result is a list of plain-text spans with
// style flags, rendered as React elements.
//
// App/src/format.cpp implements the same rules for the desktop app; both
// are checked against format-cases.json, so keep them in step.

// "Word" characters: markers next to them do not count, so 2*3*4 and
// snake_case_names stay as typed. Any non-ASCII character counts as a word
// character, which keeps the rule identical in UTF-16 (here) and UTF-8 (C++).
const isWord = (ch) => ch !== undefined && (/[A-Za-z0-9_]/.test(ch) || ch.charCodeAt(0) > 127)
const isSpace = (ch) => ch === ' ' || ch === '\t' || ch === '\n' || ch === '\r'

// Characters a link does not end with (they belong to the sentence).
const TRAILING = '.,;:!?\'"]'

/** Length of the http(s) link starting at `i`, or 0. */
function linkAt(s, i) {
  if (i > 0 && isWord(s[i - 1])) return 0
  const scheme = s.startsWith('https://', i) ? 8 : s.startsWith('http://', i) ? 7 : 0
  if (!scheme) return 0
  let end = i + scheme
  while (end < s.length && !isSpace(s[end])) end++
  for (;;) {
    const last = s[end - 1]
    if (TRAILING.includes(last)) { end--; continue }
    if (last === ')') {
      const url = s.slice(i, end)
      if (url.split(')').length > url.split('(').length) { end--; continue }
    }
    break
  }
  return end - i > scheme ? end - i : 0
}

/** Index of the closing `marker` for content starting at `from`, or -1. */
function closing(s, from, marker) {
  for (let k = from + 1; k < s.length; k++) {
    if (!s.startsWith(marker, k)) continue
    if (isSpace(s[k - 1])) continue
    if (isWord(s[k + marker.length])) continue
    // A single * or _ next to another one is part of a double marker.
    if (marker.length === 1 && (s[k - 1] === marker || s[k + 1] === marker)) continue
    return k
  }
  return -1
}

/** A marker can open emphasis if a word follows and none precedes. */
const canOpen = (s, i, n) => !isWord(s[i - 1]) && i + n < s.length && !isSpace(s[i + n])

export function parseFormatting(text) {
  const out = []
  const push = (span) => {
    if (!span.text) return
    const prev = out.at(-1)
    if (prev && prev.bold === span.bold && prev.italic === span.italic && prev.code === span.code &&
        !prev.href && !span.href) prev.text += span.text
    else out.push(span)
  }
  // Text with links inside, all with the same style.
  const pushLinks = (s, style) => {
    let start = 0
    for (let i = 0; i < s.length; i++) {
      const n = linkAt(s, i)
      if (!n) continue
      push({ text: s.slice(start, i), ...style })
      push({ text: s.slice(i, i + n), ...style, href: s.slice(i, i + n) })
      i += n - 1
      start = i + 1
    }
    push({ text: s.slice(start), ...style })
  }

  const plain = { bold: false, italic: false, code: false }
  let start = 0
  let i = 0
  while (i < text.length) {
    const c = text[i]
    let span = null
    if (c === '`') {
      const j = text.indexOf('`', i + 1)
      if (j > i + 1) span = { end: j + 1, inner: text.slice(i + 1, j), style: { ...plain, code: true } }
    } else if (text.startsWith('**', i) && canOpen(text, i, 2)) {
      const j = closing(text, i + 2, '**')
      if (j > 0) span = { end: j + 2, inner: text.slice(i + 2, j), style: { ...plain, bold: true } }
    } else if ((c === '*' || c === '_') && text[i + 1] !== c && canOpen(text, i, 1)) {
      const j = closing(text, i + 1, c)
      if (j > 0) span = { end: j + 1, inner: text.slice(i + 1, j), style: { ...plain, italic: true } }
    }
    if (span) {
      pushLinks(text.slice(start, i), plain)
      if (span.style.code) push({ text: span.inner, ...span.style })
      else pushLinks(span.inner, span.style)
      i = span.end
      start = i
    } else {
      i++
    }
  }
  pushLinks(text.slice(start), plain)

  // Only set flags are kept, which keeps the shared test cases short.
  return out.map((s) => {
    const span = { text: s.text }
    for (const k of ['bold', 'italic', 'code']) if (s[k]) span[k] = true
    if (s.href) span.href = s.href
    return span
  })
}
