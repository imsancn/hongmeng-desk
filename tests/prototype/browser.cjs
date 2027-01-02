// SPDX-License-Identifier: AGPL-3.0-only
// Shared offline browser harness. No real devices, system clipboard or downloads.
const { before, after, test } = require('node:test')
const assert = require('node:assert/strict')
const { existsSync } = require('node:fs')
const path = require('node:path')
const { pathToFileURL } = require('node:url')
const { chromium } = require(require.resolve('playwright', { paths: [__dirname, path.dirname(process.execPath)] }))

const docs = path.resolve(__dirname, '../../docs')
const external = process.env.OHDESK_PREVIEW_DIR
const previews = external ? path.resolve(external) : path.join(docs, 'design/previews')
const allowed = pathToFileURL(previews + path.sep).href
const pageUrl = filename => pathToFileURL(path.join(previews, filename)).href
const executablePath = [
  process.env.OHDESK_CHROMIUM,
  chromium.executablePath(),
  ...[process.env.ProgramFiles, process.env['ProgramFiles(x86)'], process.env.LOCALAPPDATA]
    .filter(Boolean)
    .flatMap(root => ['Google/Chrome/Application/chrome.exe', 'Microsoft/Edge/Application/msedge.exe']
      .map(name => path.join(root, name)))
].find(p => p && existsSync(p))

let browser
before(async () => {
  browser = await chromium.launch({ executablePath, headless: true, args: ['--disable-background-networking', '--disable-sync'] })
})
after(async () => { await browser?.close() })

function browserScenario(demo, title, hash, run) {
  test(title, { timeout: 45000 }, async t => {
    const page = await browser.newPage({
      viewport: { width: 1156, height: 860 }, acceptDownloads: false, offline: true, colorScheme: 'light'
    })
    const errors = []
    t.after(async () => {
      await page.close()
      assert.deepEqual(errors, [], 'unexpected browser errors or external activity')
    })
    page.on('pageerror', ex => errors.push(ex.message))
    page.on('console', msg => { if (msg.type() === 'error') errors.push(msg.text()) })
    page.context().on('request', request => {
      if (!request.url().startsWith('file:')) errors.push('network request')
      else if (external && !request.url().startsWith(allowed)) errors.push('file outside extracted preview')
    })
    page.on('download', () => errors.push('download'))
    page.on('filechooser', () => errors.push('file picker'))
    await page.addInitScript(() => {
      const forbidden = () => { throw new Error('System clipboard access in the offline demo') }
      Object.defineProperty(navigator, 'clipboard', { value: {
        read: forbidden, write: forbidden, readText: forbidden, writeText: forbidden
      } })
    })
    page.setDefaultTimeout(3000)
    await page.clock.install({ time: new Date('2026-12-01T01:00:00Z') })
    await page.clock.pauseAt(new Date('2026-12-01T01:00:02Z'))
    await page.goto(demo + '#' + hash)
    const button = (action, id) => page.locator('button[data-action="' + action + '"]' +
      (id === undefined ? '' : '[data-id="' + id + '"]'))
    const click = (action, id) => button(action, id).click()
    const key = chord => page.keyboard.press(chord)
    const copy = async id => { await click('select', id); await key('Control+c') }
    const text = selector => page.locator(selector).textContent()
    const has = async (value, selector = '#app') => {
      const actual = await text(selector)
      assert.ok(actual.includes(value), 'Expected "' + value + '" in ' + selector + ', found ' + actual.slice(-280))
    }
    const count = async (selector, n) => assert.equal(await page.locator(selector).count(), n, selector)
    const tick = (milliseconds = 5000) => page.clock.runFor(milliseconds)
    const viewport = async (width, height) => { await page.setViewportSize({ width, height }) }
    const fits = async () => {
      const issues = await page.evaluate(() => {
        const problems = []
        if (document.documentElement.scrollWidth > innerWidth) problems.push('page width')
        for (const el of document.querySelectorAll('button, .pane, dialog[open], .task, .approval-card, .inbox, .device, .file, .folder, .review, #task')) {
          if (el.clientWidth && el.scrollWidth > el.clientWidth + 1) problems.push(el.outerHTML.slice(0, 120))
        }
        return problems
      })
      assert.deepEqual(issues, [], 'clipping at ' + JSON.stringify(page.viewportSize()))
    }
    const tab = async side => {
      if (await button('tab', side).isVisible()) await click('tab', side)
    }
    const snapshot = async name => {
      if (external || process.env.OHDESK_UPDATE_PREVIEWS !== '1') return
      await page.mouse.move(1, 1)
      await page.locator('.wrap').screenshot({ path: path.join(previews, name + '.png'), animations: 'disabled' })
    }
    await run({ page, click, button, key, copy, has, text, count, tick, viewport, fits, tab, snapshot })
  })
}

function scenariosFor(filename) {
  const demo = pageUrl(filename)
  return { demo, scenario: (title, hash, run) => browserScenario(demo, title, hash, run) }
}
module.exports = { docs, pageUrl, scenariosFor }
