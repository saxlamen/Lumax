import { readFileSync } from 'node:fs'
import { JSDOM } from 'jsdom'
import { afterEach, beforeEach, expect, it } from 'vitest'

const html = readFileSync('tools/macos-verify/touch-test.html', 'utf8')
let page
const get = id => page.document.getElementById(id)
const press = code => page.document.dispatchEvent(new page.KeyboardEvent('keydown', { code }))
function tap(x, y, isPrimary = true) {
  get('stage').onpointerdown({ clientX: x, clientY: y, button: 0, isPrimary, pointerType: 'touch', preventDefault() {} })
}

beforeEach(() => {
  page = new JSDOM(html, { runScripts: 'dangerously', url: 'https://lumax.test/' }).window
  page.innerWidth = 1000
  page.innerHeight = 800
  get('start').click()
})
afterEach(() => page.close())

it('separates touch scaling from fixed offsets on each axis', () => {
  for (const [x, y] of [[500,400],[100,80],[500,80],[900,80],[900,400],[900,720],[500,720],[100,720],[100,400]]) {
    tap(x * 0.93 + 10, y * 1.05 - 8)
  }
  expect(get('results').hidden).toBe(false)
  expect(get('metrics').textContent).toContain('0.930')
  expect(get('metrics').textContent).toContain('1.050')
  expect(get('summary').textContent).toContain('10.0 px')
  expect(get('summary').textContent).toContain('-8.0 px')
  expect(get('rows').rows.length).toBe(9)
})

it('keeps edge hits and missing points, skips secondary input, and supports undo', () => {
  tap(400, 300, false)
  expect(get('guide').textContent).toContain('1 / 9')
  tap(500, 400)
  tap(0, 0)
  for (let i = 0; i < 7; i++) press('KeyS')
  expect(get('summary').textContent).toContain('貼邊')
  expect(get('metrics').querySelector('strong').textContent).toBe('—')
  get('undo').click()
  press('KeyU')
  expect(get('guide').textContent).toContain('8 / 9')
  press('KeyS')
  tap(100, 400)
  expect(get('title').textContent).toContain('3 / 9')
  get('again').click()
  expect(get('intro').hidden).toBe(false)
  expect(get('last').hidden).toBe(false)
  const stored = JSON.parse(page.localStorage.getItem('lumax.touch.last.v1'))
  expect(stored.samples).toHaveLength(9)
  page.innerWidth = 1200
  get('last').click()
  expect(get('size').textContent).toContain('1000 × 800')
  expect(get('title').textContent).toContain('3 / 9')
})

it('aborts a measurement when viewport dimensions change', () => {
  page.innerWidth = 800
  page.dispatchEvent(new page.Event('resize'))
  expect(get('stage').hidden).toBe(true)
  expect(get('notice').textContent).toContain('尺寸')
})
