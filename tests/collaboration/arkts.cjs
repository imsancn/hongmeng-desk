// SPDX-License-Identifier: AGPL-3.0-only
// Execute the project's non-UI ArkTS with the same SDK as the HAP. This harness
// intentionally cannot reach a real device manager, clock, or credential store.
const { readFileSync } = require('node:fs')
const path = require('node:path')
const root = path.resolve(__dirname, '../..')
const home = process.env.HMDESK_TOOL_HOME || path.join(root, '.local')
const ts = require(path.join(home, 'sdk/23/ets/build-tools/ets-loader/node_modules/typescript'))
const scripts = new Map()

function load(file, modules = {}, globals = {}) {
  if (!scripts.has(file)) {
    const source = readFileSync(path.join(root, 'ohos/entry/src/main/ets', file + '.ets'), 'utf8')
    scripts.set(file, ts.transpileModule(source, {
      compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS }
    }).outputText)
  }
  const exports = {}
  const requireStub = name => {
    if (!Object.hasOwn(modules, name)) throw new Error('Unexpected dependency: ' + name)
    return modules[name]
  }
  new Function('exports', 'require', ...Object.keys(globals), scripts.get(file))(
    exports, requireStub, ...Object.values(globals))
  return exports
}

function timers() {
  let sequence = 0
  const live = new Map()
  const schedule = (fn, ms) => {
    const id = ++sequence
    live.set(id, { fn, ms })
    return id
  }
  const clear = id => { live.delete(id) }
  const first = () => live.values().next().value
  return { live, first, globals: { setInterval: schedule, clearInterval: clear,
    setTimeout: schedule, clearTimeout: clear } }
}
module.exports = { load, timers }
