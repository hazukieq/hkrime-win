#!/usr/bin/env node
/**
 * Comprehensive UI & bridge-protocol test suite for hkrime-win HkrimeSettings
 * (src/settings/settings_ui.html + src/settings/settings_main.cc).
 *
 * Zero external npm dependencies: uses Node 22+ built-in fetch/WebSocket +
 * headless Chrome/Chromium via Chrome DevTools Protocol (CDP).
 *
 * Run with:
 *   node scripts/test_settings_ui.mjs
 */

import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');
const HTML_PATH = path.join(REPO_ROOT, 'src', 'settings', 'settings_ui.html');
const CC_PATH = path.join(REPO_ROOT, 'src', 'settings', 'settings_main.cc');

// ---------------------------------------------------------------------------
// 1. Static Bridge Contract Audit (settings_ui.html <-> settings_main.cc)
// ---------------------------------------------------------------------------
function runStaticContractAudit() {
  const html = fs.readFileSync(HTML_PATH, 'utf8');
  const cc = fs.readFileSync(CC_PATH, 'utf8');

  // Extract JS post('action', ...) calls
  const jsActions = new Set();
  for (const m of html.matchAll(/\bpost\(\s*['"]([^'"]+)['"]/g)) {
    jsActions.add(m[1]);
  }
  assert.ok(jsActions.size >= 10, `Expected >= 10 JS bridge actions, found ${jsActions.size}`);

  // Extract C++ HandleWebMessage a == "action" branches
  const ccActions = new Set();
  for (const m of cc.matchAll(/\ba\s*==\s*"([^"]+)"/g)) {
    ccActions.add(m[1]);
  }
  const missingInCc = [...jsActions].filter(a => !ccActions.has(a));
  assert.deepEqual(
    missingInCc,
    [],
    `JS posts actions not handled by settings_main.cc: ${missingInCc.join(', ')}`
  );

  // Extract message types sent by C++ and handled by JS
  const ccTypes = new Set();
  for (const m of cc.matchAll(/\\"type\\":\\"([^\\"]+)\\"/g)) {
    ccTypes.add(m[1]);
  }
  const jsTypes = new Set();
  for (const m of html.matchAll(/msg\.type\s*===\s*['"]([^'"]+)['"]/g)) {
    jsTypes.add(m[1]);
  }
  const missingInJs = [...ccTypes].filter(t => !jsTypes.has(t));
  assert.deepEqual(
    missingInJs,
    [],
    `C++ posts msg.type values not handled by settings_ui.html: ${missingInJs.join(', ')}`
  );

  // Verify critical config fields are both serialized in BuildStateJson and applied in ApplyConfigFromJson
  const requiredFields = [
    'traditional',
    'emoji',
    'kaomoji',
    'custom_phrase',
    'english_mix',
    'quick_menu',
    'sync_dir',
    'device_id',
    'horizontal',
    'inline_preedit',
    'preedit_style',
    'comment_mode',
    'color_scheme',
    'color_mode',
    'page_size',
    'active_schema',
    'enabled_schemas',
    'custom_fuzzy_rules',
  ];
  for (const field of requiredFields) {
    assert.ok(
      cc.includes(`\\"${field}\\":`),
      `BuildStateJson missing field "${field}"`
    );
    assert.ok(
      cc.includes(`"${field}"`),
      `ApplyConfigFromJson missing field "${field}"`
    );
  }

  // Verify --page clamp covers all 6 tabs (0..5, including About)
  const clampMatch = cc.match(/std::clamp\([^,]+,\s*0,\s*(\d+)\)/);
  assert.ok(clampMatch, 'Could not find --page std::clamp in wWinMain');
  assert.ok(
    Number(clampMatch[1]) >= 5,
    `--page clamp upper bound is ${clampMatch[1]}, expected >= 5 to include About tab`
  );

  console.log(
    `[PASS] Static bridge contract audit: ${jsActions.size} JS actions matched in C++, ` +
      `${ccTypes.size} msg types matched in JS, ${requiredFields.length} config fields verified.`
  );
}

// ---------------------------------------------------------------------------
// 2. Headless Chrome CDP Client (zero external dependencies)
// ---------------------------------------------------------------------------
function findChromeBinary() {
  const candidates = [
    process.env.CHROME_BIN,
    '/usr/bin/google-chrome',
    '/usr/bin/google-chrome-stable',
    '/usr/bin/chromium',
    '/usr/bin/chromium-browser',
    'C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe',
    'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe',
  ].filter(Boolean);
  for (const bin of candidates) {
    if (fs.existsSync(bin)) return bin;
  }
  throw new Error(`No Chromium/Chrome/Edge binary found. Checked: ${candidates.join(', ')}`);
}

async function launchHeadlessChrome(chromeBin, userDataDir) {
  const args = [
    '--headless=new',
    '--disable-gpu',
    '--no-sandbox',
    '--disable-dev-shm-usage',
    '--remote-debugging-port=0',
    `--user-data-dir=${userDataDir}`,
    '--window-size=960,720',
    'about:blank',
  ];
  const proc = spawn(chromeBin, args, { stdio: ['ignore', 'pipe', 'pipe'] });
  const wsUrl = await new Promise((resolve, reject) => {
    let stderr = '';
    const timer = setTimeout(() => {
      reject(new Error(`Timed out waiting for Chrome DevTools WS URL. stderr:\n${stderr}`));
    }, 10000);
    proc.stderr.on('data', chunk => {
      stderr += chunk.toString();
      const m = stderr.match(/DevTools listening on (ws:\/\/[^\s]+)/);
      if (m) {
        clearTimeout(timer);
        resolve(m[1]);
      }
    });
    proc.on('exit', code => {
      clearTimeout(timer);
      reject(new Error(`Chrome exited early (${code}). stderr:\n${stderr}`));
    });
  });

  // Fetch page target WebSocket URL
  const baseUrl = new URL(wsUrl);
  const resp = await fetch(`http://${baseUrl.host}/json/list`);
  const targets = await resp.json();
  const pageTarget = targets.find(t => t.type === 'page') || targets[0];
  assert.ok(pageTarget && pageTarget.webSocketDebuggerUrl, 'No page target found in Chrome');
  return { proc, pageWsUrl: pageTarget.webSocketDebuggerUrl };
}

class CdpClient {
  constructor(ws) {
    this.ws = ws;
    this.nextId = 1;
    this.pending = new Map();
    this.listeners = new Map();
    ws.addEventListener('message', ev => {
      const msg = JSON.parse(ev.data.toString());
      if (msg.id) {
        const p = this.pending.get(msg.id);
        if (p) {
          this.pending.delete(msg.id);
          if (msg.error) p.reject(new Error(msg.error.message || JSON.stringify(msg.error)));
          else p.resolve(msg.result);
        }
      } else if (msg.method) {
        const arr = this.listeners.get(msg.method) || [];
        for (const fn of arr) fn(msg.params);
      }
    });
  }

  static async connect(wsUrl) {
    const ws = new WebSocket(wsUrl);
    await new Promise((resolve, reject) => {
      ws.addEventListener('open', resolve, { once: true });
      ws.addEventListener('error', reject, { once: true });
    });
    return new CdpClient(ws);
  }

  on(method, fn) {
    if (!this.listeners.has(method)) this.listeners.set(method, []);
    this.listeners.get(method).push(fn);
  }

  send(method, params = {}) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }

  async eval(expression) {
    const res = await this.send('Runtime.evaluate', {
      expression,
      returnByValue: true,
      awaitPromise: true,
    });
    if (res.exceptionDetails) {
      throw new Error(
        `Page eval exception: ${res.exceptionDetails.text} ${JSON.stringify(res.exceptionDetails.exception || {})}`
      );
    }
    return res.result ? res.result.value : undefined;
  }

  close() {
    try {
      this.ws.close();
    } catch {}
  }
}

// ---------------------------------------------------------------------------
// 3. Mock State Factory (mirrors BuildStateJson in settings_main.cc)
// ---------------------------------------------------------------------------
function makeMockState(overrides = {}) {
  const base = {
    sys_dark: false,
    user_dir: 'C:\\Users\\Test\\AppData\\Roaming\\hkrime',
    is_custom_user_dir: false,
    model_count: 2,
    models_list: [
      { id: 'zh-hans.klm', title: '通用汉语文法模型', size: '18.2 MB' },
      { id: 'zh-hans_tlm.bin', title: '通用汉语神经模型', size: '7.6 MB' },
    ],
    config: {
      traditional: false,
      emoji: true,
      kaomoji: true,
      custom_phrase: true,
      english_mix: true,
      predict_mode: 'off',
      quick_menu: true,
      grammar: true,
      neural_lm: true,
      fuzzy_mn: false,
      fuzzy_pt: false,
      fuzzy_nng: false,
      typo_corrections: false,
      custom_fuzzy_rules: '',
      sync_dir: '',
      device_id: 'win-test-pc',
      color_scheme: 'default',
      color_mode: 'auto',
      horizontal: true,
      page_size: 5,
      inline_preedit: true,
      preedit_style: 'composition',
      comment_mode: 'auto',
      active_schema: 'hakka',
      enabled_schemas: ['hakka', 'rime_ice', 'double_pinyin_flypy', 'japanese', 'wubi86'],
      schemas: {},
    },
    palette: {
      bg: '#ffffff',
      border: '#e5e7eb',
      text: '#1f2328',
      preedit: '#57606a',
      accent: '#2563eb',
      selected_bg: '#2563eb',
      selected_text: '#ffffff',
    },
    schemas: [
      {
        id: 'hakka',
        name: '高峰客语',
        version: '2.0.0',
        author: 'hazukieq',
        description: '广西玉林兴业高峰镇客家话',
        kind: 'phonetic',
        kind_label: '音码',
        layouts: 'qwerty, twelvekey',
        dictionary: 'hakka',
        script: 'hans',
        support_note: '',
        has_table: false,
        has_phonology: true,
        has_transliteration: false,
        has_grammar_model: true,
        table_auto_select: false,
        table_completion: false,
        table_max_code_length: 0,
        table_guide_tokens: [],
        double_pinyin_initials: [],
        phonology_multigraph_initials: ['ng', 'nz', 'th'],
        phonology_codas: ['m', 'n', 'ng', 'p', 't', 'k'],
        phonology_suffix_only: ['r'],
        support_level: 2,
        enabled: true,
        active: true,
      },
      {
        id: 'rime_ice',
        name: '雾凇拼音',
        version: '1.0.0',
        author: 'iDvel',
        description: '现代全拼词库',
        kind: 'phonetic',
        kind_label: '音码',
        layouts: 'qwerty',
        dictionary: 'rime_ice',
        script: 'hans',
        support_note: '',
        has_table: false,
        has_phonology: true,
        has_transliteration: false,
        has_grammar_model: true,
        table_auto_select: false,
        table_completion: false,
        table_max_code_length: 0,
        table_guide_tokens: [],
        double_pinyin_initials: [],
        phonology_multigraph_initials: ['zh', 'ch', 'sh'],
        phonology_codas: ['n', 'ng'],
        phonology_suffix_only: [],
        support_level: 2,
        enabled: true,
        active: false,
      },
      {
        id: 'wubi86',
        name: '五笔86',
        version: '1.0.0',
        author: 'hkrime',
        description: '经典 86 五笔码表',
        kind: 'table',
        kind_label: '码表',
        layouts: 'qwerty',
        dictionary: 'wubi86',
        script: 'hans',
        support_note: '',
        has_table: true,
        has_phonology: false,
        has_transliteration: false,
        has_grammar_model: false,
        table_auto_select: true,
        table_completion: true,
        table_max_code_length: 4,
        table_guide_tokens: ['a', 's', 'd', 'f'],
        double_pinyin_initials: [],
        phonology_multigraph_initials: [],
        phonology_codas: [],
        phonology_suffix_only: [],
        support_level: 2,
        enabled: true,
        active: false,
      },
      {
        id: 'double_pinyin_flypy',
        name: '小鹤双拼',
        version: '1.0.0',
        author: 'hkrime',
        description: '小鹤双拼方案',
        kind: 'double_pinyin',
        kind_label: '双拼',
        layouts: 'qwerty',
        dictionary: 'rime_ice',
        script: 'hans',
        support_note: '',
        has_table: false,
        has_phonology: true,
        has_transliteration: false,
        has_grammar_model: true,
        table_auto_select: false,
        table_completion: false,
        table_max_code_length: 0,
        table_guide_tokens: [],
        double_pinyin_initials: ['u → sh', 'i → ch', 'v → zh'],
        phonology_multigraph_initials: ['zh', 'ch', 'sh'],
        phonology_codas: ['n', 'ng'],
        phonology_suffix_only: [],
        support_level: 2,
        enabled: true,
        active: false,
      },
      {
        id: 'japanese',
        name: '日本語',
        version: '1.0.0',
        author: 'Google Mozc OSS',
        description: '日语罗马音假名汉字转换方案',
        kind: 'phonetic',
        kind_label: '音码',
        layouts: 'qwerty, physic',
        dictionary: 'ja_dicts/words.tsv',
        script: 'ja',
        support_note: '',
        has_table: false,
        has_phonology: false,
        has_transliteration: true,
        has_grammar_model: false,
        table_auto_select: false,
        table_completion: false,
        table_max_code_length: 0,
        table_guide_tokens: [],
        double_pinyin_initials: [],
        phonology_multigraph_initials: [],
        phonology_codas: [],
        phonology_suffix_only: [],
        support_level: 2,
        enabled: true,
        active: false,
      },
    ],
    themes: [
      { id: 'default', name: '苹果浅色', bg: '#ffffff', border: '#e5e7eb', text: '#111827', accent: '#2563eb' },
      { id: 'dark', name: '深邃夜色', bg: '#1e1e22', border: '#383842', text: '#f3f4f6', accent: '#60a5fa' },
      { id: 'system', name: '跟随系统', bg: '#f8fafc', border: '#cbd5e1', text: '#0f172a', accent: '#0284c7' },
    ],
    onboarding: {
      schemas_ok: true,
      tsf_ok: true,
      models: [
        { title: '客语文法模型', size_label: '1.2 MB', installed: true, installed_size: '1.2 MB' },
        { title: '通用汉语文法模型', size_label: '14 MB', installed: true, installed_size: '14.0 MB' },
        { title: '通用汉语神经模型', size_label: '7.6 MB', installed: false, installed_size: '' },
        { title: '手写识别模型', size_label: '6.1 MB', installed: false, installed_size: '' },
      ],
    },
  };
  return {
    ...base,
    ...overrides,
    config: { ...base.config, ...(overrides.config || {}) },
  };
}

// ---------------------------------------------------------------------------
// 4. End-to-End Headless Browser UI Test
// ---------------------------------------------------------------------------
async function runHeadlessUiTests() {
  const chromeBin = findChromeBinary();
  const tmpProfile = fs.mkdtempSync(path.join(os.tmpdir(), 'hkrime-win-ui-test-'));
  const { proc, pageWsUrl } = await launchHeadlessChrome(chromeBin, tmpProfile);
  const cdp = await CdpClient.connect(pageWsUrl);

  const pageErrors = [];
  const consoleErrors = [];

  try {
    await cdp.send('Page.enable');
    await cdp.send('Runtime.enable');

    cdp.on('Runtime.exceptionThrown', params => {
      pageErrors.push(
        params.exceptionDetails?.exception?.description ||
          params.exceptionDetails?.text ||
          JSON.stringify(params)
      );
    });
    cdp.on('Runtime.consoleAPICalled', params => {
      if (params.type === 'error') {
        consoleErrors.push(params.args.map(a => a.value ?? a.description).join(' '));
      }
    });

    // Inject mock window.chrome.webview bridge before page script runs
    await cdp.send('Page.addScriptToEvaluateOnNewDocument', {
      source: `
        window.__postedMessages = [];
        window.__webviewListeners = [];
        window.chrome = window.chrome || {};
        window.chrome.webview = {
          postMessage(msg) {
            window.__postedMessages.push(typeof msg === 'string' ? JSON.parse(msg) : msg);
          },
          addEventListener(type, fn) {
            if (type === 'message') window.__webviewListeners.push(fn);
          }
        };
        window.__emitNative = function(payload) {
          for (const fn of window.__webviewListeners) {
            fn({ data: payload });
          }
        };
      `,
    });

    const loadDone = new Promise(resolve => cdp.on('Page.loadEventFired', resolve));
    await cdp.send('Page.navigate', { url: pathToFileURL(HTML_PATH).href });
    await loadDone;

    // 4.1 Initial ready handshake
    const initialPosts = await cdp.eval('window.__postedMessages');
    assert.ok(
      initialPosts.some(m => m.action === 'ready'),
      `Expected page to post('ready') on load, got: ${JSON.stringify(initialPosts)}`
    );

    // Helper to send native state and clear posted buffer
    async function pushState(stateObj, page = -1) {
      await cdp.eval(
        `window.__emitNative(${JSON.stringify({ type: 'state', page, state: stateObj })}); true;`
      );
    }
    async function clearPosts() {
      await cdp.eval('window.__postedMessages = []; true;');
    }
    async function getPosts() {
      return cdp.eval('window.__postedMessages');
    }

    // 4.2 Push realistic state and verify all 6 nav items render cleanly
    const mockState = makeMockState();
    await pushState(mockState, 0);

    const navCount = await cdp.eval(`document.querySelectorAll('#nav .nav-item').length`);
    assert.equal(navCount, 6, `Expected 6 sidebar nav items, got ${navCount}`);

    for (let i = 0; i < 6; i++) {
      await cdp.eval(`document.querySelectorAll('#nav .nav-item')[${i}].click(); true;`);
      const text = await cdp.eval(`document.getElementById('main').innerText`);
      assert.ok(text.trim().length > 20, `Page ${i} rendered empty content`);
      assert.ok(!text.includes('undefined'), `Page ${i} leaked literal "undefined"`);
      assert.ok(!text.includes('NaN'), `Page ${i} leaked literal "NaN"`);
      assert.ok(!text.includes('[object Object]'), `Page ${i} leaked "[object Object]"`);
    }

    // 4.3 General page interactions: switches, user dir, sync dir, syncNow
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[0].click(); true;`);
    await clearPosts();

    // Click Traditional button
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main button'))
        .find(b => b.textContent.trim() === '繁體').click(); true;
    `);
    // Click Quick Menu & English Mix rows
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('快捷菜单')).click();
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('中英混输')).click();
      true;
    `);
    // Click directory & sync buttons
    await cdp.eval(`
      const btn = label => Array.from(document.querySelectorAll('#main button')).find(b => b.textContent.trim() === label);
      btn('更换目录').click();
      btn('选择目录').click();
      btn('立即同步').click();
      true;
    `);
    // Verify '恢复默认' is disabled when is_custom_user_dir=false
    const resetDisabledDefault = await cdp.eval(`
      Array.from(document.querySelectorAll('#main button'))
        .find(b => b.textContent.trim() === '恢复默认').disabled
    `);
    assert.equal(resetDisabledDefault, true, '恢复默认 should be disabled for default dir');

    const generalPosts = await getPosts();
    assert.ok(
      generalPosts.some(m => m.action === 'saveConfig' && m.config?.traditional === true),
      'Clicking 繁體 should post saveConfig({traditional:true})'
    );
    assert.ok(
      generalPosts.some(m => m.action === 'saveConfig' && m.config?.quick_menu === false),
      'Clicking 快捷菜单 should post saveConfig({quick_menu:false})'
    );
    assert.ok(
      generalPosts.some(m => m.action === 'saveConfig' && m.config?.english_mix === false),
      'Clicking 中英混输 should post saveConfig({english_mix:false})'
    );
    assert.ok(generalPosts.some(m => m.action === 'chooseUserDir'), 'Missing chooseUserDir');
    assert.ok(generalPosts.some(m => m.action === 'chooseSyncDir'), 'Missing chooseSyncDir');
    assert.ok(generalPosts.some(m => m.action === 'syncNow'), 'Missing syncNow');

    // Push updated state with custom user dir + sync dir and verify UI reflects it
    const updatedState = makeMockState({
      user_dir: 'D:\\HKRIME-Custom',
      is_custom_user_dir: true,
      config: {
        sync_dir: 'D:\\OneDrive\\hkrime-sync',
        quick_menu: false,
      },
    });
    await pushState(updatedState, 0);
    const generalText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(generalText.includes('D:\\HKRIME-Custom'), 'Custom user_dir not rendered');
    assert.ok(generalText.includes('D:\\OneDrive\\hkrime-sync'), 'sync_dir not rendered');
    const resetDisabledCustom = await cdp.eval(`
      Array.from(document.querySelectorAll('#main button'))
        .find(b => b.textContent.trim() === '恢复默认').disabled
    `);
    assert.equal(resetDisabledCustom, false, '恢复默认 should be enabled for custom dir');
    await clearPosts();
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main button'))
        .find(b => b.textContent.trim() === '恢复默认').click(); true;
    `);
    assert.ok(
      (await getPosts()).some(m => m.action === 'resetUserDir'),
      'Clicking 恢复默认 should post resetUserDir'
    );

    // 4.4 Schemas page: open detail (table schema wubi86), test Escape back
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[1].click(); true;`);
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('五笔86')).click(); true;
    `);
    const detailText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(detailText.includes('满码自动上屏'), 'Table schema detail missing auto_select');
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);
    const backToListText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(backToListText.includes('已启用 5 个方案'), 'Escape failed to return to schema list');

    // 4.4b Data-driven grammar, fuzzy switches & custom_fuzzy_rules across schemas
    // (a) hakka: full 4 fuzzy switches + grammar + custom_fuzzy_rules input
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('高峰客语')).click(); true;
    `);
    const hakkaDetail = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(hakkaDetail.includes('整句语法模型'), 'hakka should show grammar switch');
    assert.ok(hakkaDetail.includes('-m / -n 韵尾模糊'), 'hakka should show -m/-n fuzzy');
    assert.ok(hakkaDetail.includes('-p / -t 入声韵尾模糊'), 'hakka should show -p/-t fuzzy');
    assert.ok(hakkaDetail.includes('-n / -ng 前后鼻音模糊'), 'hakka should show -n/-ng fuzzy');
    assert.ok(hakkaDetail.includes('ht→th'), 'hakka typo hint should include ht→th');
    assert.ok(hakkaDetail.includes('自定义模糊音规则'), 'hakka should show custom_fuzzy_rules');
    await clearPosts();
    await cdp.eval(`
      const inp = document.querySelector('input[data-field="custom_fuzzy_rules"]');
      inp.value = ' ~n=l, @gn>ng ';
      inp.dispatchEvent(new Event('change', { bubbles: true }));
      true;
    `);
    assert.ok(
      (await getPosts()).some(
        m => m.action === 'saveConfig' && m.config?.schemas?.hakka?.custom_fuzzy_rules === '~n=l, @gn>ng'
      ),
      'Editing custom_fuzzy_rules should post trimmed per-schema override'
    );
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);

    // (b) rime_ice: only -n/-ng + Mandarin typo hints (no -m/-n, no -p/-t, no ht→th) + custom rules
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('雾凇拼音')).click(); true;
    `);
    const iceDetail = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(iceDetail.includes('整句语法模型'), 'rime_ice should show grammar switch');
    assert.ok(!iceDetail.includes('-m / -n 韵尾模糊'), 'rime_ice must not show -m/-n fuzzy');
    assert.ok(!iceDetail.includes('-p / -t 入声韵尾模糊'), 'rime_ice must not show -p/-t fuzzy');
    assert.ok(iceDetail.includes('-n / -ng 前后鼻音模糊'), 'rime_ice should show -n/-ng fuzzy');
    assert.ok(iceDetail.includes('gn→ng、na→an、ni→in'), 'rime_ice typo hint mismatch');
    assert.ok(!iceDetail.includes('ht→th'), 'rime_ice must not show Hakka ht→th');
    assert.ok(iceDetail.includes('自定义模糊音规则'), 'rime_ice should show custom_fuzzy_rules');
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);

    // (c) double_pinyin_flypy: inherits -n/-ng from base_phonology, no phonetic typo_corrections
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('小鹤双拼')).click(); true;
    `);
    const dpDetail = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(dpDetail.includes('整句语法模型'), 'double_pinyin should show grammar switch');
    assert.ok(dpDetail.includes('-n / -ng 前后鼻音模糊'), 'double_pinyin should inherit -n/-ng');
    assert.ok(!dpDetail.includes('常见按键纠错'), 'double_pinyin must not show phonetic typo_corrections');
    assert.ok(dpDetail.includes('自定义模糊音规则'), 'double_pinyin should show custom_fuzzy_rules');
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);

    // (d) japanese (transliteration, no grammar_models): neither grammar nor fuzzy section
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('日本語')).click(); true;
    `);
    const jaDetail = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(!jaDetail.includes('整句语法模型'), 'japanese must not show grammar switch');
    assert.ok(!jaDetail.includes('模糊音与纠错'), 'japanese must not show Chinese fuzzy section');
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);

    // 4.5 Candidate page: horizontal/vertical, page_size stepper, inline preedit
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[2].click(); true;`);
    await clearPosts();
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main button')).find(b => b.textContent.trim() === '竖排').click();
      Array.from(document.querySelectorAll('#main .stepper button'))[1].click();
      true;
    `);
    const candPosts = await getPosts();
    assert.ok(candPosts.some(m => m.action === 'saveConfig' && m.config?.horizontal === false));
    assert.ok(candPosts.some(m => m.action === 'saveConfig' && m.config?.page_size === 6));

    // 4.6 Theme page: color_scheme, refreshThemes, openThemesDir
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[3].click(); true;`);
    await clearPosts();
    await cdp.eval(`
      document.querySelectorAll('#main .theme-card')[1].click();
      Array.from(document.querySelectorAll('#main button')).find(b => b.textContent.trim() === '刷新').click();
      Array.from(document.querySelectorAll('#main button')).find(b => b.textContent.trim() === '主题目录').click();
      true;
    `);
    const themePosts = await getPosts();
    assert.ok(themePosts.some(m => m.action === 'saveConfig' && m.config?.color_scheme === 'dark'));
    assert.ok(themePosts.some(m => m.action === 'refreshThemes'));
    assert.ok(themePosts.some(m => m.action === 'openThemesDir'));

    // 4.7 Onboarding page: progress & toast native messages + saveLastPage memory
    await clearPosts();
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[4].click(); true;`);
    assert.ok(
      (await getPosts()).some(m => m.action === 'saveLastPage' && m.page === 4),
      'Switching nav tab should persist last page via saveLastPage'
    );
    await cdp.eval(`
      window.__emitNative({ type: 'progress', status: '正在下载 通用汉语文法模型…', progress: 0.5 });
      window.__emitNative({ type: 'toast', text: '跨设备词库同步完成' });
      true;
    `);
    const obText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(obText.includes('正在下载 通用汉语文法模型'), 'Progress status not displayed');
    const toastText = await cdp.eval(`document.getElementById('toast').innerText`);
    assert.ok(toastText.includes('跨设备词库同步完成'), 'Toast message not displayed');
    await cdp.eval(`window.__emitNative({ type: 'progress', status: '', progress: 0 }); true;`);

    // 4.7b General page: 3-way predict_mode control
    await clearPosts();
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[0].click(); true;`);
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .script-picker button'))
        .find(b => b.textContent.trim() === 'Tab 触发').click(); true;
    `);
    assert.ok(
      (await getPosts()).some(m => m.action === 'saveConfig' && m.config?.predict_mode === 'tab'),
      'Clicking Tab 触发 should save predict_mode=tab'
    );

    // 4.8 About page -> Wiki detail -> openUrl -> back
    await cdp.eval(`document.querySelectorAll('#nav .nav-item')[5].click(); true;`);
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('使用文档 / Wiki')).click(); true;
    `);
    const wikiText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(wikiText.includes('快捷键速查'), 'Wiki detail missing shortcuts section');
    assert.ok(wikiText.includes('多方案共用词库'), 'Wiki detail missing shared-dict section');
    await clearPosts();
    await cdp.eval(`
      Array.from(document.querySelectorAll('#main .row.clickable'))
        .find(r => r.textContent.includes('在浏览器中打开在线 Wiki')).click(); true;
    `);
    assert.ok(
      (await getPosts()).some(
        m => m.action === 'openUrl' && m.url === 'https://github.com/hazukieq/hkrime/wiki'
      ),
      'Wiki external link should post openUrl'
    );
    await cdp.eval(`document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape' })); true;`);
    const aboutText = await cdp.eval(`document.getElementById('main').innerText`);
    assert.ok(aboutText.includes('开源许可与隐私声明'), 'Escape failed to return to About page');

    // 4.9 Zero runtime JS/console errors across entire session
    assert.deepEqual(pageErrors, [], `Unhandled page JS exceptions: ${pageErrors.join(' | ')}`);
    assert.deepEqual(consoleErrors, [], `Console errors: ${consoleErrors.join(' | ')}`);

    console.log(
      '[PASS] Headless Chrome UI tests: 6 pages, General/Sync/Dir, Schema detail, ' +
        'Candidate preview, Themes, Onboarding progress/toast, About/Wiki, 0 JS errors.'
    );
  } finally {
    cdp.close();
    try {
      proc.kill('SIGTERM');
    } catch {}
    fs.rmSync(tmpProfile, { recursive: true, force: true });
  }
}

runStaticContractAudit();
await runHeadlessUiTests();
