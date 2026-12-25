/* Safe Sentinel admin console — shell, authentication, monitoring, events,
   users and system pages. Requires admin-config.js for configuration editors. */
(function () {
  'use strict';

  var $ = function (id) { return document.getElementById(id); };

  var ROLE_RANK = { viewer: 0, operator: 1, admin: 2 };

  var PAGES = [
    { id: 'setup', title: 'Guided setup', min: 'admin', group: 'Start here', render: function (el) { return window.SSWizard ? window.SSWizard.render(el) : null; } },
    { id: 'live', title: 'Live Overview', min: 'viewer', group: 'Live & alerts', action: function () { window.location.href = '/live'; } },
    { id: 'events', title: 'Alerts & events', min: 'viewer', group: 'Live & alerts', render: renderEvents },
    { id: 'dashboard', title: 'Console overview', min: 'viewer', group: 'Live & alerts', render: renderDashboard },
    { id: 'cameras', title: 'Cameras & health', min: 'viewer', group: 'Live & alerts', render: renderCamerasMonitor },
    { id: 'preview', title: 'Live preview', min: 'viewer', group: 'Live & alerts', render: renderPreview },
    { id: 'baseline', title: 'Baseline learning', min: 'viewer', group: 'Live & alerts', render: renderBaseline },
    { id: 'zones', title: 'Zones, masks & rules', min: 'admin', group: 'Technical console', render: function (el) { return window.SSConfig.renderZonesPage(el); } },
    { id: 'config-cameras', title: 'Cameras & streams', min: 'admin', group: 'Technical console', render: function (el) { return window.SSConfig.renderConfigCameras(el); } },
    { id: 'schedules', title: 'Schedules', min: 'admin', group: 'Technical console', render: function (el) { return window.SSConfig.renderSchedulesPage(el); } },
    { id: 'channels', title: 'Alert channels', min: 'admin', group: 'Technical console', render: function (el) { return window.SSConfig.renderChannelsPage(el); } },
    { id: 'raw', title: 'Advanced JSON', min: 'admin', group: 'Technical console', render: function (el) { return window.SSConfig.renderRawConfigPage(el); } },
    { id: 'users', title: 'Users & roles', min: 'admin', group: 'System', render: renderUsers },
    { id: 'system', title: 'System & backup', min: 'admin', group: 'System', render: renderSystem },
    { id: 'about', title: 'Version & licenses', min: 'viewer', group: 'System', render: renderAbout }
  ];

  var PAGE_SUBTITLES = {
    live: 'The simple, calm view of your cameras and alerts',
    events: 'Every detected moment with snapshot, clip and operator status',
    dashboard: 'Health, activity and storage at a glance',
    cameras: 'Stream status, previews and connection diagnostics',
    preview: 'Pull a fresh frame from any camera',
    baseline: 'What “normal” looks like for each camera and zone',
    setup: 'Add a camera and a watch in five simple steps',
    zones: 'Draw detection areas and decide what matters when',
    'config-cameras': 'Streams, privacy masks, models and retention',
    schedules: 'When your site is watched and when alerts are armed',
    channels: 'Where notifications go and what is waiting to send',
    raw: 'Review or edit the full site configuration as JSON',
    users: 'Accounts, roles and access',
    system: 'Service health, maintenance, backup and restore',
    about: 'Released version, bundled components and licenses'
  };

  var NAV_ICONS = {
    live: '<rect x="3" y="5" width="18" height="13" rx="2.5"/><path d="m9.5 9.5 4.5 2.5-4.5 2.5v-5Z" fill="currentColor" stroke="none"/>',
    events: '<path d="M12 4a6 6 0 0 0-6 6v3.5L4.5 16h15L18 13.5V10a6 6 0 0 0-6-6Z"/><path d="M10 19a2 2 0 0 0 4 0"/>',
    dashboard: '<rect x="3" y="3" width="7.5" height="7.5" rx="2"/><rect x="13.5" y="3" width="7.5" height="7.5" rx="2"/><rect x="3" y="13.5" width="7.5" height="7.5" rx="2"/><rect x="13.5" y="13.5" width="7.5" height="7.5" rx="2"/>',
    cameras: '<path d="M4 7h11a1 1 0 0 1 1 1v8a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1V8a1 1 0 0 1 1-1Z"/><path d="m16 10.5 4.2-2.6v8.2L16 13.5"/>',
    preview: '<circle cx="12" cy="12" r="3"/><path d="M2.5 12S6 5.5 12 5.5 21.5 12 21.5 12 18 18.5 12 18.5 2.5 12 2.5 12Z"/>',
    baseline: '<path d="M3 17.5 8 11l3.5 3.5L15 8l6 9.5"/><path d="M3 20.5h18"/>',
    setup: '<path d="M5 4v4M3 6h4M14 4l.9 2.1L17 7l-2.1.9L14 10l-.9-2.1L11 7l2.1-.9L14 4Z"/><path d="m4 20 9.5-9.5a2.2 2.2 0 0 1 3 3L7 23" transform="translate(0 -2)"/>',
    zones: '<path d="M4 7V4h3M20 7V4h-3M4 17v3h3M20 17v3h-3"/><path d="m8 12 3 3 5-6"/>',
    'config-cameras': '<rect x="3" y="6" width="13" height="12" rx="2"/><path d="m16 10 5-3v10l-5-3"/><circle cx="9.5" cy="12" r="2.2"/>',
    schedules: '<circle cx="12" cy="12" r="8.5"/><path d="M12 7.5V12l3 2"/>',
    channels: '<path d="m4 11 15-6-4 14-3.5-5.5L4 11Z"/><path d="m11.5 13.5 3-3"/>',
    raw: '<path d="m8 8-4 4 4 4M16 8l4 4-4 4M13.5 5l-3 14"/>',
    users: '<circle cx="9" cy="8" r="3.2"/><path d="M3 20c0-3.2 2.7-5.5 6-5.5s6 2.3 6 5.5"/><path d="M16 4.7a3.2 3.2 0 0 1 0 6.5M17.5 14.8c2.1.6 3.5 2.4 3.5 5.2"/>',
    system: '<path d="M12 3.5 4.5 6.7v5c0 4.1 3 7.1 7.5 9.1 4.5-2 7.5-5 7.5-9.1v-5L12 3.5Z"/><path d="M12 9v3.5M12 15.5v.2"/>',
    about: '<circle cx="12" cy="12" r="8.5"/><path d="M12 11v5M12 7.8v.2"/>'
  };

  var state = {
    me: null,
    csrf: '',
    activePage: null,
    pageCleanup: null,
    configDoc: null,
    draftDoc: null,
    configVersion: 0,
    draftDirty: false,
    configUndo: [],
    configReport: null,
    configLoading: null,
    editor: { cameraId: null, tab: 'zones', tool: 'select', selected: null, pending: null, pendingDirection: null, drag: null, undo: [], aspect: 16 / 9, snapshotUrl: null, snapshotImg: null, snapshotFor: null, snapshotFailed: false, ruleDraft: null, ruleIndex: -1 },
    configCameraDraft: null,
    configScheduleDraft: null,
    configChannelDraft: null,
    events: { filters: {}, selectedId: null },
    userList: []
  };

  function esc(value) {
    return String(value === undefined || value === null ? '' : value)
      .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
  }

  function clone(value) { return JSON.parse(JSON.stringify(value)); }

  function fmtTime(utc) {
    if (!utc) { return ''; }
    var date = new Date(utc);
    if (isNaN(date.getTime())) { return String(utc); }
    return date.toLocaleString();
  }

  var toastTimer = null;
  function toast(message, isError) {
    var el = $('toast');
    el.textContent = message;
    el.classList.toggle('error', !!isError);
    el.classList.toggle('ok', !isError);
    el.classList.remove('hidden');
    if (toastTimer) { clearTimeout(toastTimer); }
    toastTimer = setTimeout(function () { el.classList.add('hidden'); }, 3600);
  }

  function closeModal() {
    var root = $('modal-root');
    root.innerHTML = '';
  }

  function openModal(html) {
    var root = $('modal-root');
    root.innerHTML = '<div class="modal-backdrop" id="modal-backdrop"><div class="modal">' + html + '</div></div>';
    $('modal-backdrop').addEventListener('click', function (event) {
      if (event.target === $('modal-backdrop')) { closeModal(); }
    });
    return root;
  }

  function confirmDialog(message, opts) {
    opts = opts || {};
    return new Promise(function (resolve) {
      openModal('<h2>' + esc(opts.title || 'Please confirm') + '</h2>' +
        '<p class="confirm-text">' + esc(message) + '</p>' +
        '<div class="btn-row modal-actions"><button type="button" class="btn ghost" id="ss-confirm-cancel">' + esc(opts.cancelLabel || 'Cancel') + '</button>' +
        '<button type="button" class="btn ' + (opts.danger ? 'danger' : 'primary') + '" id="ss-confirm-ok">' + esc(opts.okLabel || 'Confirm') + '</button></div>');
      var settled = false;
      function finish(value) {
        if (settled) { return; }
        settled = true;
        document.removeEventListener('keydown', onKey);
        var backdrop = $('modal-backdrop');
        if (backdrop) { backdrop.removeEventListener('click', onBackdrop); }
        closeModal();
        resolve(value);
      }
      function onKey(event) { if (event.key === 'Escape') { finish(false); } }
      function onBackdrop(event) { if (event.target === $('modal-backdrop')) { finish(false); } }
      document.addEventListener('keydown', onKey);
      var backdrop = $('modal-backdrop');
      if (backdrop) {
        var clone = backdrop.cloneNode(true);
        backdrop.parentNode.replaceChild(clone, backdrop);
        clone.addEventListener('click', onBackdrop);
      }
      $('ss-confirm-cancel').addEventListener('click', function () { finish(false); });
      $('ss-confirm-ok').addEventListener('click', function () { finish(true); });
      $('ss-confirm-ok').focus();
    });
  }

  function promptDialog(message, opts) {
    opts = opts || {};
    return new Promise(function (resolve) {
      openModal('<h2>' + esc(opts.title || 'Enter a value') + '</h2>' +
        '<label>' + esc(message) + '<input id="ss-prompt-input" type="' + esc(opts.inputType || 'text') + '" value="' + esc(opts.value || '') + '" autocomplete="off"></label>' +
        '<div class="btn-row modal-actions"><button type="button" class="btn ghost" id="ss-prompt-cancel">Cancel</button>' +
        '<button type="button" class="btn primary" id="ss-prompt-ok">' + esc(opts.okLabel || 'Save') + '</button></div>');
      var settled = false;
      function finish(value) {
        if (settled) { return; }
        settled = true;
        document.removeEventListener('keydown', onKey);
        var backdrop = $('modal-backdrop');
        if (backdrop) { backdrop.removeEventListener('click', onBackdrop); }
        closeModal();
        resolve(value);
      }
      function onKey(event) { if (event.key === 'Escape') { finish(null); } }
      function onBackdrop(event) { if (event.target === $('modal-backdrop')) { finish(null); } }
      document.addEventListener('keydown', onKey);
      var backdrop = $('modal-backdrop');
      if (backdrop) {
        var clone = backdrop.cloneNode(true);
        backdrop.parentNode.replaceChild(clone, backdrop);
        clone.addEventListener('click', onBackdrop);
      }
      $('ss-prompt-cancel').addEventListener('click', function () { finish(null); });
      $('ss-prompt-ok').addEventListener('click', function () { finish($('ss-prompt-input').value); });
      $('ss-prompt-input').addEventListener('keydown', function (event) {
        if (event.key === 'Enter') { event.preventDefault(); finish($('ss-prompt-input').value); }
      });
      $('ss-prompt-input').focus();
      $('ss-prompt-input').select();
    });
  }

  async function api(method, path, body, opts) {
    opts = opts || {};
    var headers = {};
    if (method !== 'GET' && !opts.noCsrf && state.csrf) { headers['X-CSRF-Token'] = state.csrf; }
    var init = { method: method, credentials: 'same-origin', headers: headers };
    if (opts.raw !== undefined) {
      init.body = opts.raw;
      headers['Content-Type'] = opts.contentType || 'application/octet-stream';
    } else if (body !== undefined && body !== null) {
      headers['Content-Type'] = 'application/json';
      init.body = JSON.stringify(body);
    }
    var response;
    try {
      response = await fetch(path, init);
    } catch (err) {
      throw Object.assign(new Error('Cannot reach Safe Sentinel. Is the service running?'), { status: 0 });
    }
    if (response.status === 401 && path !== '/api/auth/login' && path !== '/api/setup') {
      if (state.me) { onSessionLost(); }
      throw Object.assign(new Error('Your session has expired. Please sign in again.'), { status: 401 });
    }
    if (opts.blob) {
      if (!response.ok) {
        var msg = 'Request failed (' + response.status + ')';
        try { var errBody = await response.json(); if (errBody && errBody.error && errBody.error.message) { msg = errBody.error.message; } } catch (err) { /* ignore */ }
        throw Object.assign(new Error(msg), { status: response.status });
      }
      return { blob: await response.blob(), headers: response.headers };
    }
    var text = await response.text();
    var data = null;
    try { data = text ? JSON.parse(text) : {}; } catch (err) { data = null; }
    if (!response.ok) {
      var message = 'Request failed (' + response.status + ')';
      if (data && data.error && data.error.message) { message = data.error.message; }
      throw Object.assign(new Error(message), { status: response.status, data: data });
    }
    return data;
  }

  function can(minRole) {
    if (!state.me) { return false; }
    return (ROLE_RANK[state.me.user.role] || 0) >= (ROLE_RANK[minRole] || 0);
  }

  // ---------------------------------------------------------------------------
  // Auth screen
  // ---------------------------------------------------------------------------
  function showAuth(mode) {
    $('app').classList.add('hidden');
    $('auth-screen').classList.remove('hidden');
    $('setup-panel').classList.toggle('hidden', mode !== 'setup');
    $('login-panel').classList.toggle('hidden', mode !== 'login');
    $('setup-error').classList.add('hidden');
    $('login-error').classList.add('hidden');
    if (mode === 'setup') { $('setup-token').focus(); } else { $('login-username').focus(); }
  }

  function showFormError(id, message) {
    var el = $(id);
    el.textContent = message;
    el.classList.remove('hidden');
  }

  function onSessionLost() {
    state.me = null;
    state.csrf = '';
    if (state.pageCleanup) { try { state.pageCleanup(); } catch (err) { /* ignore */ } state.pageCleanup = null; }
    closeModal();
    showAuth('login');
  }

  async function onSetupSubmit(event) {
    event.preventDefault();
    var token = $('setup-token').value.trim();
    var username = $('setup-username').value.trim();
    var password = $('setup-password').value;
    var confirmValue = $('setup-confirm').value;
    if (password !== confirmValue) { showFormError('setup-error', 'Passwords do not match.'); return; }
    $('setup-error').classList.add('hidden');
    var body = { token: token, username: username, password: password };
    var siteName = $('setup-site').value.trim();
    var timezone = $('setup-timezone').value.trim();
    if (siteName) { body.site_name = siteName; }
    if (timezone) { body.timezone = timezone; }
    try {
      await api('POST', '/api/setup', body, { noCsrf: true });
      const login = await api('POST', '/api/auth/login', { username: username, password: password }, { noCsrf: true });
      if (login.user.role === 'operator') { window.location.href = '/guard'; return; }
      if (login.user.role === 'admin') { window.location.hash = '#setup'; }
      await enterApp(await api('GET', '/api/auth/me'));
    } catch (err) {
      showFormError('setup-error', err.message || 'Setup failed');
    }
  }

  async function onLoginSubmit(event) {
    event.preventDefault();
    var username = $('login-username').value.trim();
    var password = $('login-password').value;
    $('login-error').classList.add('hidden');
    try {
      var login = await api('POST', '/api/auth/login', { username: username, password: password }, { noCsrf: true });
      var role = login.user && login.user.role;
      if (role === 'operator') { window.location.href = '/guard'; return; }
      await enterApp(await api('GET', '/api/auth/me'));
      if (role === 'viewer') { window.location.href = '/live'; }
    } catch (err) {
      showFormError('login-error', err.message || 'Sign in failed');
    }
  }

  async function logout() {
    try { await api('POST', '/api/auth/logout', {}); } catch (err) { /* ignore */ }
    state.me = null;
    state.csrf = '';
    state.configDoc = null;
    state.draftDoc = null;
    state.configVersion = 0;
    state.draftDirty = false;
    state.configUndo = [];
    state.events.selectedId = null;
    if (state.pageCleanup) { try { state.pageCleanup(); } catch (err) { /* ignore */ } state.pageCleanup = null; }
    if (window.location.hash) { history.replaceState(null, '', window.location.pathname); }
    closeModal();
    showAuth('login');
  }

  async function enterApp(me) {
    state.me = me;
    state.csrf = me.csrf_token || '';
    $('auth-screen').classList.add('hidden');
    $('app').classList.remove('hidden');
    var username = (me.user && me.user.username) || '?';
    var role = (me.user && me.user.role) || '';
    $('user-badge').innerHTML = '<span class="user-avatar" aria-hidden="true">' + esc(username.slice(0, 1)) + '</span>' +
      '<span class="user-meta"><strong>' + esc(username) + '</strong><span class="user-role">' + esc(role) + '</span></span>';
    $('site-title').textContent = me.site_name || '';
    $('site-title').classList.toggle('hidden', !me.site_name);
    renderNav();
    updateTopbarVersion();
    var initial = (window.location.hash || '').replace(/^#\/?/, '');
    var page = PAGES.filter(function (p) { return p.id === initial; })[0];
    if (!page || !can(page.min) || page.action) { initial = can('admin') ? 'setup' : 'dashboard'; }
    await navigate(initial, { hash: false });
  }

  function updateTopbarVersion() {
    var pill = $('config-version');
    if (can('admin') && state.configVersion > 0) {
      pill.textContent = 'config v' + state.configVersion;
      pill.classList.remove('hidden');
    } else {
      pill.classList.add('hidden');
    }
  }

  function renderNav() {
    var nav = $('nav');
    var html = '';
    var lastGroup = '';
    PAGES.forEach(function (page) {
      if (!can(page.min)) { return; }
      if (page.group && page.group !== lastGroup) {
        lastGroup = page.group;
        html += '<div class="nav-section">' + esc(page.group) + '</div>';
      }
      var icon = NAV_ICONS[page.id] ? '<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-linecap="round" stroke-linejoin="round">' + NAV_ICONS[page.id] + '</svg>' : '';
      html += '<button type="button" class="nav-item" data-page="' + page.id + '">' + icon + '<span>' + esc(page.title) + '</span></button>';
    });
    nav.innerHTML = html;
    nav.querySelectorAll('[data-page]').forEach(function (button) {
      button.addEventListener('click', function () {
        var id = button.dataset.page;
        var page = PAGES.filter(function (p) { return p.id === id; })[0];
        if (page && page.action) { page.action(); return; }
        navigate(id);
      });
    });
  }

  async function navigate(pageId, opts) {
    opts = opts || {};
    var page = PAGES.filter(function (p) { return p.id === pageId; })[0];
    if (!page || page.action || !can(page.min)) {
      pageId = can('admin') ? 'setup' : 'dashboard';
      page = PAGES.filter(function (p) { return p.id === pageId; })[0] || PAGES[0];
    }
    if (state.pageCleanup) { try { state.pageCleanup(); } catch (err) { /* ignore */ } state.pageCleanup = null; }
    closeModal();
    state.activePage = pageId;
    if (opts.hash !== false) { try { history.replaceState(null, '', '#' + pageId); } catch (err) { /* ignore */ } }
    $('page-title').textContent = page.title;
    var subtitle = $('page-subtitle');
    if (subtitle) { subtitle.textContent = PAGE_SUBTITLES[pageId] || ''; }
    document.title = page.title + ' · Safe Sentinel';
    document.querySelectorAll('.nav-item').forEach(function (item) {
      item.classList.toggle('active', item.dataset.page === pageId);
    });
    var content = $('content');
    content.innerHTML = '<div class="card"><span class="muted">Loading…</span></div>';
    try {
      await page.render(content);
    } catch (err) {
      if (err && err.status === 401) { return; }
      content.innerHTML = '<div class="card"><div class="form-error">' + esc(err.message || 'Page failed to load') + '</div></div>';
    }
  }

  // ---------------------------------------------------------------------------
  // Configuration lifecycle helpers (used by admin-config.js)
  // ---------------------------------------------------------------------------
  async function ensureConfigLoaded(force) {
    if (state.configDoc && !force) { return; }
    if (state.configLoading && !force) { return state.configLoading; }
    state.configLoading = (async function () {
      var data = await api('GET', '/api/config');
      state.configDoc = data.config;
      state.configVersion = data.config_version;
      var draftData = await api('GET', '/api/config/draft');
      if (draftData && draftData.draft) {
        state.draftDoc = draftData.draft;
        state.draftDirty = true;
      } else {
        state.draftDoc = clone(state.configDoc);
        state.draftDirty = false;
      }
      state.configUndo = [];
      state.configReport = null;
      state.configCameraDraft = null;
      state.configScheduleDraft = null;
      state.configChannelDraft = null;
      updateTopbarVersion();
      updateConfigToolbar();
    })();
    try { await state.configLoading; } finally { state.configLoading = null; }
  }

  function updateConfigToolbar() {
    var status = $('config-status');
    if (!status) { return; }
    var text = 'Effective config version ' + state.configVersion + ' • ';
    text += state.draftDirty ? 'draft has unsaved changes' : 'draft matches the saved copy';
    status.textContent = text;
    var discard = $('cfg-discard');
    if (discard) { discard.disabled = !state.draftDirty; }
  }

  function markDirty() {
    state.draftDirty = true;
    updateConfigToolbar();
  }

  function pushConfigUndo() {
    if (!state.draftDoc) { return; }
    state.configUndo.push(clone(state.draftDoc));
    if (state.configUndo.length > 25) { state.configUndo.shift(); }
  }

  function renderConfigReport(report) {
    var box = $('config-report');
    if (!box) { return; }
    if (!report) { box.innerHTML = ''; return; }
    var ok = !!report.ok;
    var errors = Array.isArray(report.errors) ? report.errors : [];
    var warnings = Array.isArray(report.warnings) ? report.warnings : [];
    var html = '<div class="report ' + (ok && errors.length === 0 ? 'ok' : 'error') + '">';
    html += '<strong>' + (ok && errors.length === 0 ? 'Configuration is valid' : 'Validation failed') + '</strong>';
    if (errors.length > 0) {
      html += '<ul>' + errors.map(function (e) {
        return '<li><span class="path">' + esc(e.path || '(root)') + '</span> — ' + esc(e.message || e.code || '') + ' <span class="muted">[' + esc(e.code || '') + ']</span></li>';
      }).join('') + '</ul>';
    }
    if (warnings.length > 0) {
      html += '<div class="muted small" style="margin-top:6px">Warnings</div><ul>' + warnings.map(function (w) {
        return '<li><span class="path">' + esc(w.path || '(root)') + '</span> — ' + esc(w.message || w.code || '') + '</li>';
      }).join('') + '</ul>';
    }
    html += '</div>';
    box.innerHTML = html;
  }

  async function saveDraft() {
    try {
      await api('PUT', '/api/config/draft', state.draftDoc);
      state.draftDirty = false;
      updateConfigToolbar();
      toast('Draft saved');
    } catch (err) { toast(err.message, true); }
  }

  async function validateDraft() {
    try {
      var report = await api('POST', '/api/config/validate', state.draftDoc);
      state.configReport = report;
      renderConfigReport(report);
      toast(report.ok ? 'Configuration is valid' : 'Validation failed — see errors above', !report.ok);
    } catch (err) { toast(err.message, true); }
  }

  async function applyDraft() {
    try {
      var result = await api('POST', '/api/config/apply', state.draftDoc);
      state.draftDirty = false;
      state.configReport = null;
      toast('Configuration applied — version ' + result.config_version);
      await ensureConfigLoaded(true);
      var current = state.activePage || 'dashboard';
      await navigate(current, { hash: false });
    } catch (err) {
      if (err.data && err.data.errors) {
        state.configReport = err.data;
        renderConfigReport(err.data);
        toast('Configuration was not applied — see errors above', true);
      } else if (err.status !== 401) {
        toast(err.message, true);
      }
    }
  }

  async function discardDraft() {
    if (!(await confirmDialog('Discard the saved draft and reload the effective configuration?', { title: 'Discard draft', okLabel: 'Discard draft', danger: true }))) { return; }
    try {
      await api('DELETE', '/api/config/draft', {});
      await ensureConfigLoaded(true);
      toast('Draft discarded');
      await navigate(state.activePage || 'dashboard', { hash: false });
    } catch (err) { toast(err.message, true); }
  }

  async function configShell(container) {
    await ensureConfigLoaded(false);
    container.innerHTML = '' +
      '<div class="config-toolbar" id="config-toolbar">' +
      '  <span id="config-status" class="muted small"></span>' +
      '  <span class="spacer"></span>' +
      '  <button type="button" class="btn small" id="cfg-undo">Undo</button>' +
      '  <button type="button" class="btn small" id="cfg-save">Save draft</button>' +
      '  <button type="button" class="btn small" id="cfg-validate">Validate</button>' +
      '  <button type="button" class="btn primary small" id="cfg-apply">Apply changes</button>' +
      '  <button type="button" class="btn ghost small" id="cfg-discard">Discard draft</button>' +
      '</div>' +
      '<div id="config-report"></div>' +
      '<div id="config-body" class="content" style="padding:0"></div>';
    $('cfg-save').addEventListener('click', saveDraft);
    $('cfg-validate').addEventListener('click', validateDraft);
    $('cfg-apply').addEventListener('click', applyDraft);
    $('cfg-discard').addEventListener('click', discardDraft);
    $('cfg-undo').addEventListener('click', function () {
      if (state.configUndo.length === 0) { toast('Nothing to undo'); return; }
      state.draftDoc = state.configUndo.pop();
      markDirty();
      toast('Last edit undone');
      navigate(state.activePage || 'zones', { hash: false });
    });
    updateConfigToolbar();
    renderConfigReport(state.configReport);
    return { body: $('config-body') };
  }

  // ---------------------------------------------------------------------------
  // Dashboard
  // ---------------------------------------------------------------------------
  async function renderDashboard(container) {
    var health = null;
    var stats = null;
    var camerasData = null;
    var outbox = null;
    var eventsData = null;
    var baseline = null;
    var results = await Promise.all([
      api('GET', '/api/system/health').catch(function () { return null; }),
      api('GET', '/api/events/stats?days=7').catch(function () { return null; }),
      api('GET', '/api/cameras').catch(function () { return null; }),
      can('admin') ? api('GET', '/api/alerts/outbox?limit=5').catch(function () { return null; }) : Promise.resolve(null),
      api('GET', '/api/events?limit=8').catch(function () { return null; }),
      api('GET', '/api/baseline/coverage').catch(function () { return null; })
    ]);
    health = results[0]; stats = results[1]; camerasData = results[2]; outbox = results[3]; eventsData = results[4]; baseline = results[5];
    var baselineSummary = baseline && baseline.summary ? baseline.summary : null;
    var baselineText = baseline
      ? Number(baseline.coverage_percent || 0).toFixed(1) + '%' +
        (baselineSummary ? ' — ' + (baselineSummary.warmed || 0) + ' warmed, ' + (baselineSummary.warming_up || 0) + ' warming up' : '')
      : '—';
    var cameras = camerasData && camerasData.cameras ? camerasData.cameras : [];
    var online = cameras.filter(function (c) { return c.enabled && c.health && c.health.state === 'streaming'; }).length;
    var enabled = cameras.filter(function (c) { return c.enabled; }).length;
    var days = stats && stats.by_day ? stats.by_day : [];
    var maxDay = 1;
    days.forEach(function (d) { if (d.count > maxDay) { maxDay = d.count; } });

    var html = '<div class="grid stats">' +
      '<div class="card stat-card"><span class="stat-value">' + online + ' / ' + enabled + '</span><span class="stat-label">Cameras online</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + (stats ? stats.unreviewed : '—') + '</span><span class="stat-label">Unreviewed events</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + (stats ? stats.total : '—') + '</span><span class="stat-label">Events stored</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + (outbox ? outbox.pending : (health ? health.components.alerts.outbox_pending : '—')) + '</span><span class="stat-label">Alerts pending in outbox</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + (baseline ? Number(baseline.coverage_percent || 0).toFixed(1) + '%' : '—') + '</span><span class="stat-label">Baseline coverage' + (baseline && !baseline.enabled ? ' (off)' : '') + '</span></div>' +
      '</div>';

    html += '<div class="grid two">' +
      '<div class="card"><h2>Events — last 7 days</h2><div class="bars">';
    days.forEach(function (day) {
      var pct = Math.round((day.count / maxDay) * 100);
      html += '<div class="bar-col"><div class="bar" style="height:' + Math.max(2, pct) + '%" title="' + esc(day.date) + ': ' + day.count + '"></div><span class="bar-label">' + esc(String(day.date).slice(5)) + '</span></div>';
    });
    if (days.length === 0) { html += '<span class="muted">No event data yet.</span>'; }
    html += '</div></div>';

    html += '<div class="card"><h2>System health</h2>';
    if (health) {
      var comp = health.components || {};
      html += '<dl class="kv">' +
        '<dt>Status</dt><dd><span class="badge ' + (health.status === 'ok' ? 'good' : 'warn') + '">' + esc(health.status) + '</span></dd>' +
        '<dt>Database</dt><dd>' + (comp.database && comp.database.ok ? 'ok' : 'problem') + '</dd>' +
        '<dt>Config version</dt><dd>' + esc(comp.config ? comp.config.version : '') + '</dd>' +
        '<dt>Evidence codecs</dt><dd>' + esc((comp.evidence && comp.evidence.codec_chain || []).join(' → ') || '—') + '</dd>' +
        '<dt>Baseline</dt><dd>' + esc(baselineText) + '</dd>' +
        '<dt>Disk usage</dt><dd>' + (comp.evidence && comp.evidence.disk_usage_ratio !== undefined ? Math.round(comp.evidence.disk_usage_ratio * 100) + '%' : '—') + '</dd>' +
        '<dt>Uptime</dt><dd>' + esc(Math.round(health.uptime_s || 0)) + ' s</dd>' +
        '</dl>';
    } else {
      html += '<p class="muted">System health is unavailable.</p>';
    }
    html += '</div></div>';

    html += '<div class="card"><h2>Cameras</h2><div class="table-wrap"><table><thead><tr><th>Camera</th><th>State</th><th>Enabled</th><th>FPS</th><th>Reconnects</th><th>Last frame</th></tr></thead><tbody>';
    cameras.forEach(function (cam) {
      var h = cam.health || {};
      var stateValue = h.state || 'unknown';
      var badge = stateValue === 'streaming' ? 'good' : (stateValue === 'reconnecting' || stateValue === 'connecting' ? 'warn' : 'bad');
      html += '<tr><td><strong>' + esc(cam.name || cam.id) + '</strong><br><span class="muted small mono">' + esc(cam.id) + '</span></td>' +
        '<td><span class="badge ' + badge + '">' + esc(stateValue) + '</span></td>' +
        '<td>' + (cam.enabled ? 'yes' : 'no') + '</td>' +
        '<td>' + (h.actual_analysis_fps !== null && h.actual_analysis_fps !== undefined ? Number(h.actual_analysis_fps).toFixed(2) : '—') + '</td>' +
        '<td>' + (h.reconnects !== undefined ? h.reconnects : '—') + '</td>' +
        '<td class="small">' + esc(fmtTime(h.last_frame_utc)) + '</td></tr>';
    });
    if (cameras.length === 0) { html += '<tr><td colspan="6" class="empty">No cameras configured.</td></tr>'; }
    html += '</tbody></table></div></div>';

    html += '<div class="card"><h2>Recent events</h2><div class="table-wrap"><table><thead><tr><th>Time</th><th>Camera</th><th>Rule</th><th>Severity</th><th>Status</th><th>Clip</th></tr></thead><tbody>';
    var events = eventsData && eventsData.events ? eventsData.events : [];
    events.forEach(function (event) {
      html += '<tr class="clickable" data-dash-event="' + esc(event.event_id) + '">' +
        '<td class="small nowrap">' + esc(fmtTime(event.started_at_utc)) + '</td>' +
        '<td>' + esc(event.camera_name || event.camera_id) + '</td>' +
        '<td>' + esc(event.rule_name || event.rule_id) + '</td>' +
        '<td><span class="badge ' + esc(event.severity) + '">' + esc(event.severity) + '</span></td>' +
        '<td>' + esc(event.operator_status || '') + '</td>' +
        '<td>' + esc(event.evidence ? event.evidence.clip_status : '') + '</td></tr>';
    });
    if (events.length === 0) { html += '<tr><td colspan="6" class="empty">No events yet.</td></tr>'; }
    html += '</tbody></table></div></div>';
    container.innerHTML = html;
    container.querySelectorAll('[data-dash-event]').forEach(function (row) {
      row.addEventListener('click', function () {
        state.events.selectedId = row.dataset.dashEvent;
        navigate('events');
      });
    });
  }

  // ---------------------------------------------------------------------------
  // Cameras monitor page (health + test/snapshot)
  // ---------------------------------------------------------------------------
  async function renderCamerasMonitor(container) {
    var data = await api('GET', '/api/cameras');
    var cameras = data.cameras || [];
    if (can('admin')) {
      container.innerHTML = '<div class="form-note">Add, remove or edit cameras in <a href="#config-cameras" data-goto="config-cameras">Cameras &amp; Streams</a> (saved as a draft, then applied).</div>';
    }
    var grid = document.createElement('div');
    grid.className = 'grid two';
    container.appendChild(grid);
    grid.innerHTML = cameras.map(function (cam) {
      var h = cam.health || {};
      var stateValue = h.state || 'unknown';
      var badge = stateValue === 'streaming' ? 'good' : (stateValue === 'reconnecting' || stateValue === 'connecting' ? 'warn' : 'bad');
      return '<div class="card camera-card" data-camera="' + esc(cam.id) + '">' +
        '<div class="row"><h2 style="margin:0">' + esc(cam.name || cam.id) + '</h2><span class="badge ' + badge + '">' + esc(stateValue) + '</span></div>' +
        '<div class="muted small mono">' + esc(cam.id) + (cam.enabled ? '' : ' • disabled') + '</div>' +
        '<dl class="kv">' +
        '<dt>Stream</dt><dd>' + esc(cam.stream.transport) + ' • ' + esc(cam.stream.analysis_width) + '×' + esc(cam.stream.analysis_height) + (cam.stream.url_env ? ' • env ' + esc(cam.stream.url_env) : '') + '</dd>' +
        '<dt>Zones / rules</dt><dd>' + cam.zone_count + ' / ' + cam.rule_count + '</dd>' +
        '<dt>Analysis FPS</dt><dd>' + (h.actual_analysis_fps !== null && h.actual_analysis_fps !== undefined ? Number(h.actual_analysis_fps).toFixed(2) : '—') + '</dd>' +
        '<dt>Reconnects</dt><dd>' + (h.reconnects !== undefined ? h.reconnects : '—') + '</dd>' +
        '<dt>Last error</dt><dd class="small">' + esc(h.last_error || '—') + '</dd>' +
        '</dl>' +
        (can('admin') ? '<div class="btn-row"><button type="button" class="btn small" data-cam-test="' + esc(cam.id) + '">Snapshot</button><button type="button" class="btn small ghost" data-cam-conn="' + esc(cam.id) + '">Test new URL</button></div>' : '') +
        '</div>';
    }).join('') || '<div class="card empty">No cameras configured.</div>';
    container.querySelectorAll('[data-goto]').forEach(function (link) {
      link.addEventListener('click', function (event) { event.preventDefault(); navigate(link.dataset.goto); });
    });
    container.querySelectorAll('[data-cam-test]').forEach(function (button) {
      button.addEventListener('click', async function () {
        var camId = button.dataset.camTest;
        button.disabled = true;
        button.textContent = 'Capturing…';
        try {
          var result = await api('POST', '/api/cameras/' + encodeURIComponent(camId) + '/snapshot', null, { blob: true });
          var url = URL.createObjectURL(result.blob);
          openModal('<h2>Snapshot — ' + esc(camId) + '</h2><img class="snapshot-preview" src="' + url + '" alt="Camera snapshot"><div class="btn-row" style="margin-top:10px"><button type="button" class="btn small" id="modal-close">Close</button></div>');
          $('modal-close').addEventListener('click', function () { URL.revokeObjectURL(url); closeModal(); });
        } catch (err) {
          openModal('<h2>Snapshot failed — ' + esc(camId) + '</h2><div class="form-error">' + esc(err.message) + '</div><div class="btn-row" style="margin-top:10px"><button type="button" class="btn small" id="modal-close">Close</button></div>');
          $('modal-close').addEventListener('click', closeModal);
        } finally {
          button.disabled = false;
          button.textContent = 'Snapshot';
        }
      });
    });
    container.querySelectorAll('[data-cam-conn]').forEach(function (button) {
      button.addEventListener('click', function () {
        openModal('<h2>Test camera connection</h2>' +
          '<div class="form-grid">' +
          '<label class="span-all">RTSP URL or recorded video path <input id="test-url" placeholder="rtsp://user:pass@host:554/stream or C:\\videos\\test.mp4"></label>' +
          '<label>Transport <select id="test-transport"><option value="tcp">tcp</option><option value="udp">udp</option></select></label>' +
          '<label>Timeout (s) <input id="test-timeout" type="number" min="1" max="60" value="8"></label>' +
          '</div><div class="btn-row" style="margin-top:10px"><button type="button" class="btn primary small" id="test-run">Test connection</button><button type="button" class="btn small ghost" id="modal-close">Close</button></div>' +
          '<div id="test-result" style="margin-top:10px"></div>');
        $('modal-close').addEventListener('click', closeModal);
        $('test-run').addEventListener('click', async function () {
          var url = $('test-url').value.trim();
          var resultBox = $('test-result');
          if (!url) { resultBox.innerHTML = '<div class="form-error">Enter a URL first.</div>'; return; }
          resultBox.innerHTML = '<span class="muted">Connecting…</span>';
          try {
            var result = await api('POST', '/api/cameras/test', { url: url, transport: $('test-transport').value, timeout_seconds: Number($('test-timeout').value) || 8 });
            if (result.ok) {
              resultBox.innerHTML = '<div class="form-ok">Connected — ' + result.width + '×' + result.height + ' snapshot captured.</div>' +
                '<img class="snapshot-preview" style="margin-top:8px" src="data:image/jpeg;base64,' + result.snapshot_base64 + '" alt="Test snapshot">';
            } else {
              resultBox.innerHTML = '<div class="form-error">' + esc(result.error || 'Connection failed') + '</div>';
            }
          } catch (err) {
            resultBox.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>';
          }
        });
      });
    });
  }

  // ---------------------------------------------------------------------------
  // Live preview page
  // ---------------------------------------------------------------------------
  async function renderPreview(container) {
    var data = await api('GET', '/api/cameras');
    var cameras = data.cameras || [];
    if (cameras.length === 0) { container.innerHTML = '<div class="card empty">No cameras configured.</div>'; return; }
    container.innerHTML = '<div class="card"><div class="form-grid"><label>Camera <select id="pv-camera">' +
      cameras.map(function (c) { return '<option value="' + esc(c.id) + '">' + esc(c.name || c.id) + '</option>'; }).join('') +
      '</select></label><div class="span-all muted small" id="pv-status">Requesting preview…</div></div>' +
      '<div class="preview-box" style="margin-top:10px"><img id="pv-img" class="hidden" alt="Live preview"></div></div>';
    var img = $('pv-img');
    var status = $('pv-status');
    var url = null;
    var timer = null;
    var busy = false;
    async function tick() {
      if (busy) { return; }
      busy = true;
      var camId = $('pv-camera').value;
      try {
        var result = await api('GET', '/api/cameras/' + encodeURIComponent(camId) + '/preview.jpg', null, { blob: true });
        var nextUrl = URL.createObjectURL(result.blob);
        if (url) { URL.revokeObjectURL(url); }
        url = nextUrl;
        img.src = url;
        img.classList.remove('hidden');
        status.textContent = 'Annotated preview — ' + camId + ' — updated ' + new Date().toLocaleTimeString();
      } catch (err) {
        if (err.status === 404) {
          status.textContent = 'Waiting for the first preview frame… (keep this page open so the camera renders previews)';
        } else if (err.status !== 401) {
          status.textContent = 'Preview unavailable: ' + err.message;
        }
      } finally {
        busy = false;
      }
    }
    $('pv-camera').addEventListener('change', tick);
    state.pageCleanup = function () {
      if (timer) { clearInterval(timer); }
      if (url) { URL.revokeObjectURL(url); }
    };
    await tick();
    timer = setInterval(tick, 600);
  }

  // ---------------------------------------------------------------------------
  // Baseline page (coverage, warm-up progress, reset)
  // ---------------------------------------------------------------------------
  async function renderBaseline(container) {
    var results = await Promise.all([
      api('GET', '/api/baseline/coverage').catch(function (err) { return { error: err.message }; }),
      api('GET', '/api/events?limit=100&status=all').catch(function () { return { events: [] }; })
    ]);
    var data = results[0] || {};
    var eventsData = results[1] || {};
    if (data.error) {
      container.innerHTML = '<div class="card"><div class="form-error">' + esc(data.error) + '</div></div>';
      return;
    }
    var entries = data.coverage || [];
    var summary = data.summary || {};
    var isAdmin = can('admin');
    var html = '<div class="grid stats">' +
      '<div class="card stat-card"><span class="stat-value">' + (data.enabled ? 'On' : 'Off') + '</span><span class="stat-label">Baseline learning</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + Number(data.coverage_percent || 0).toFixed(1) + '%</span><span class="stat-label">Coverage (hour-of-week buckets)</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + esc(summary.warmed || 0) + ' / ' + esc(summary.entries || 0) + '</span><span class="stat-label">Profiles warmed</span></div>' +
      '<div class="card stat-card"><span class="stat-value">' + esc(summary.warming_up || 0) + '</span><span class="stat-label">Profiles warming up</span></div>' +
      '</div>';

    html += '<div class="card"><div class="row"><h2>Baseline coverage</h2><div class="btn-row">' +
      (isAdmin ? '<button type="button" class="btn small danger" id="bl-reset-all">Reset all baseline data</button>' : '') +
      '</div></div>' +
      '<p class="muted small">Normal traffic is learned per camera, zone, class and local hour of week. Profiles stay silent while warming up (' +
      esc(data.warmup_days) + ' days and at least ' + esc(data.min_samples_per_bucket) + ' samples per bucket). Baseline learning is configured under ' +
      '<span class="mono">runtime.baseline</span> in <a href="#raw" data-goto="raw">Advanced JSON</a>; individual zones can opt out with ' +
      '<span class="mono">baseline.enabled</span>.</p>' +
      '<div class="table-wrap"><table><thead><tr><th>Camera</th><th>Zone</th><th>Class</th><th>State</th><th>Warm-up</th><th>Samples</th><th>Warmed buckets</th><th>Coverage</th><th>Last updated</th>' +
      (isAdmin ? '<th></th>' : '') + '</tr></thead><tbody>';
    entries.forEach(function (entry) {
      var stateClass = entry.state === 'warmed' ? 'good' : (entry.state === 'disabled' ? '' : 'warn');
      var warm = entry.state === 'disabled'
        ? '—'
        : (entry.state === 'warmed' ? 'complete' : ('day ' + esc(entry.warmup_day) + ' / ' + esc(entry.warmup_days)));
      var pct = (Number(entry.coverage || 0) * 100).toFixed(1) + '%';
      html += '<tr>' +
        '<td>' + esc(entry.camera_id) + '</td>' +
        '<td>' + esc(entry.zone_name || entry.zone_id) + ' <span class="muted small mono">' + esc(entry.zone_id) + '</span></td>' +
        '<td>' + esc(entry.class_name) + '</td>' +
        '<td><span class="badge ' + stateClass + '">' + esc(entry.state) + '</span></td>' +
        '<td>' + warm + '</td>' +
        '<td>' + esc(entry.samples) + ' <span class="muted small">/ min ' + esc(entry.min_samples) + '</span></td>' +
        '<td>' + esc(entry.buckets_warmed) + ' / ' + esc(entry.buckets_expected) + ' <span class="muted small">(' + esc(entry.buckets) + ' with data)</span></td>' +
        '<td>' + esc(pct) + '</td>' +
        '<td class="small">' + esc(entry.last_updated_utc ? fmtTime(entry.last_updated_utc) : '—') + '</td>' +
        (isAdmin ? '<td class="nowrap"><button type="button" class="btn small ghost" data-bl-reset-zone="' + esc(entry.camera_id) + '|' + esc(entry.zone_id) + '">Reset zone</button></td>' : '') +
        '</tr>';
    });
    if (entries.length === 0) {
      html += '<tr><td colspan="' + (isAdmin ? 10 : 9) + '" class="empty">No baseline profiles configured.</td></tr>';
    }
    html += '</tbody></table></div></div>';

    var events = eventsData.events || [];
    var anomalies = events.filter(function (event) { return event.rule_type === 'baseline_anomaly'; });
    html += '<div class="card"><h2>Recent baseline anomalies</h2><div class="table-wrap"><table><thead><tr><th>Time</th><th>Camera</th><th>Rule</th><th>Severity</th><th>Status</th></tr></thead><tbody>';
    anomalies.forEach(function (event) {
      html += '<tr class="clickable" data-bl-event="' + esc(event.event_id) + '">' +
        '<td class="small nowrap">' + esc(fmtTime(event.started_at_utc)) + '</td>' +
        '<td>' + esc(event.camera_name || event.camera_id) + '</td>' +
        '<td>' + esc(event.rule_name || event.rule_id) + '</td>' +
        '<td><span class="badge ' + esc(event.severity) + '">' + esc(event.severity) + '</span></td>' +
        '<td>' + esc(event.operator_status || '') + '</td></tr>';
    });
    if (anomalies.length === 0) {
      html += '<tr><td colspan="5" class="empty">No baseline anomalies recorded yet.</td></tr>';
    }
    html += '</tbody></table></div></div>';
    container.innerHTML = html;

    container.querySelectorAll('[data-bl-event]').forEach(function (row) {
      row.addEventListener('click', function () {
        state.events.selectedId = row.dataset.blEvent;
        navigate('events');
      });
    });
    container.querySelectorAll('[data-goto]').forEach(function (link) {
      link.addEventListener('click', function (event) { event.preventDefault(); navigate(link.dataset.goto); });
    });
    var resetAll = $('bl-reset-all');
    if (resetAll) {
      resetAll.addEventListener('click', async function () {
        if (!(await confirmDialog('Reset all learned baseline data for every camera and zone? Profiles will start warming up again.', { title: 'Reset baseline data', okLabel: 'Reset all', danger: true }))) {
          return;
        }
        resetAll.disabled = true;
        try {
          await api('POST', '/api/baseline/reset', { scope: 'all' });
          toast('Baseline data reset');
          await renderBaseline(container);
        } catch (err) {
          toast(err.message, true);
          resetAll.disabled = false;
        }
      });
    }
    container.querySelectorAll('[data-bl-reset-zone]').forEach(function (button) {
      button.addEventListener('click', async function () {
        var parts = String(button.dataset.blResetZone || '').split('|');
        var cameraId = parts[0];
        var zoneId = parts[1];
        if (!cameraId || !zoneId) { return; }
        if (!(await confirmDialog('Reset baseline data for zone ' + zoneId + ' on camera ' + cameraId + '?', { title: 'Reset zone baseline', okLabel: 'Reset zone', danger: true }))) {
          return;
        }
        button.disabled = true;
        try {
          await api('POST', '/api/baseline/reset', { scope: 'zone', camera_id: cameraId, zone_id: zoneId });
          toast('Zone baseline data reset');
          await renderBaseline(container);
        } catch (err) {
          toast(err.message, true);
          button.disabled = false;
        }
      });
    });
  }

  // ---------------------------------------------------------------------------
  // Events page
  // ---------------------------------------------------------------------------
  async function renderEvents(container) {
    var data = await api('GET', '/api/cameras');
    var cameras = data.cameras || [];
    var f = state.events.filters;
    container.innerHTML = '<div class="card"><div class="form-grid" id="ev-filters">' +
      '<label>Camera <select id="ev-camera"><option value="">All cameras</option>' + cameras.map(function (c) { return '<option value="' + esc(c.id) + '"' + (f.camera === c.id ? ' selected' : '') + '>' + esc(c.name || c.id) + '</option>'; }).join('') + '</select></label>' +
      '<label>Severity <select id="ev-severity"><option value="">Any</option>' + ['low', 'medium', 'high', 'critical'].map(function (s) { return '<option value="' + s + '"' + (f.severity === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') + '</select></label>' +
      '<label>Status <select id="ev-status"><option value="">Any</option>' + ['unreviewed', 'confirmed', 'false_positive', 'authorized', 'uncertain', 'active', 'closed'].map(function (s) { return '<option value="' + s + '"' + (f.status === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') + '</select></label>' +
      '<label>From <input id="ev-from" type="date" value="' + esc(f.from || '') + '"></label>' +
      '<label>To <input id="ev-to" type="date" value="' + esc(f.to || '') + '"></label>' +
      '<div class="span-all btn-row"><button type="button" class="btn primary small" id="ev-search">Search</button><button type="button" class="btn small ghost" id="ev-clear">Clear</button></div>' +
      '</div></div>' +
      '<div class="card" id="ev-list"><span class="muted">Loading…</span></div>' +
      '<div class="card hidden" id="ev-detail"><span class="muted">Select an event to see details and evidence.</span></div>';

    async function loadList() {
      var f = state.events.filters;
      var params = new URLSearchParams();
      if (f.camera) { params.set('camera', f.camera); }
      if (f.severity) { params.set('severity', f.severity); }
      if (f.status) { params.set('status', f.status); }
      if (f.from) { params.set('from', f.from); }
      if (f.to) { params.set('to', f.to); }
      params.set('limit', '50');
      var listEl = $('ev-list');
      try {
        var result = await api('GET', '/api/events?' + params.toString());
        var html = '<h2>Events <span class="muted small">' + result.total + ' total</span></h2><div class="table-wrap"><table><thead><tr><th>Time</th><th>Camera</th><th>Rule</th><th>Severity</th><th>Verdict</th><th>State</th></tr></thead><tbody>';
        result.events.forEach(function (event) {
          var selected = state.events.selectedId === event.event_id;
          html += '<tr class="clickable' + (selected ? ' selected-row' : '') + '" data-event="' + esc(event.event_id) + '">' +
            '<td class="small nowrap">' + esc(fmtTime(event.started_at_utc)) + '</td>' +
            '<td>' + esc(event.camera_name || event.camera_id) + '</td>' +
            '<td>' + esc(event.rule_name || event.rule_id) + '</td>' +
            '<td><span class="badge ' + esc(event.severity) + '">' + esc(event.severity) + '</span></td>' +
            '<td>' + esc(event.operator_status || '') + '</td>' +
            '<td>' + esc(event.event_state || '') + '</td></tr>';
        });
        if (result.events.length === 0) { html += '<tr><td colspan="6" class="empty">No events match these filters.</td></tr>'; }
        html += '</tbody></table></div>';
        listEl.innerHTML = html;
        listEl.querySelectorAll('[data-event]').forEach(function (row) {
          row.addEventListener('click', function () {
            state.events.selectedId = row.dataset.event;
            loadList();
            loadDetail(row.dataset.event);
            setTimeout(function () {
              var detail = $('ev-detail');
              if (detail && !detail.classList.contains('hidden')) { detail.scrollIntoView({ behavior: 'smooth', block: 'start' }); }
            }, 160);
          });
        });
      } catch (err) {
        listEl.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>';
      }
    }

    async function loadDetail(eventId) {
      var detailEl = $('ev-detail');
      try {
        var event = await api('GET', '/api/events/' + encodeURIComponent(eventId));
        detailEl.classList.remove('hidden');
        var evidence = event.evidence || {};
        var verification = event.verification || null;
        var verificationState = verification && verification.state ? verification.state : 'unverified';
        var verificationBadge = '<span class="badge ' + (verificationState === 'verified' ? 'good' : (verificationState === 'rejected' ? 'bad' : '')) + '">' + esc(verificationState) + '</span>';
        if (verification && verification.reason) {
          verificationBadge += ' <span class="muted small">' + esc(verification.reason) +
            (verification.confidence !== undefined && verification.confidence !== null && verification.confidence !== '' ? ' (' + Math.round(Number(verification.confidence) * 100) + '%)' : '') + '</span>';
        }
        var html = '<h2>' + esc(event.rule_name || event.rule_id) + '</h2>';
        html += '<div class="event-detail">';
        html += '<div class="event-media">';
        if (event.has_snapshot) {
          html += '<a href="/api/events/' + encodeURIComponent(eventId) + '/snapshot" target="_blank" rel="noopener"><img src="/api/events/' + encodeURIComponent(eventId) + '/snapshot" alt="Event snapshot" style="max-height:280px"></a>';
        }
        if (event.has_clip) {
          html += '<video controls preload="metadata" src="/api/events/' + encodeURIComponent(eventId) + '/clip"></video>';
          html += '<div class="btn-row"><a class="btn small" href="/api/events/' + encodeURIComponent(eventId) + '/clip" download>Download clip</a><span class="muted small">Clip status: ' + esc(evidence.clip_status || '') + '</span></div>';
        } else {
          html += '<div class="muted small">No clip available (status: ' + esc(evidence.clip_status || 'unknown') + ')</div>';
        }
        html += '</div>';
        html += '<dl class="kv">' +
          '<dt>Event id</dt><dd class="mono small">' + esc(event.event_id) + '</dd>' +
          '<dt>Camera</dt><dd>' + esc(event.camera_name || event.camera_id) + '</dd>' +
          '<dt>Zone</dt><dd>' + esc(event.zone_name || event.zone_id || '—') + '</dd>' +
          '<dt>Severity / score</dt><dd><span class="badge ' + esc(event.severity) + '">' + esc(event.severity) + '</span> ' + esc(event.score !== null && event.score !== undefined ? Number(event.score).toFixed(2) : '—') + '</dd>' +
          '<dt>Started</dt><dd>' + esc(fmtTime(event.started_at_utc)) + ' <span class="muted small">(' + esc(event.started_at_utc) + ')</span></dd>' +
          '<dt>Closed</dt><dd>' + esc(fmtTime(event.closed_at_utc)) + '</dd>' +
          '<dt>Status</dt><dd>' + esc(event.event_state) + ' • ' + esc(event.operator_status) + (event.notified ? ' • notified' : '') + '</dd>' +
          '<dt>AI verification</dt><dd>' + verificationBadge + '</dd>' +
          '<dt>Acknowledged</dt><dd>' + (event.acknowledged_at_utc ? esc(fmtTime(event.acknowledged_at_utc)) + ' by ' + esc(event.acknowledged_by || '') : '—') + '</dd>' +
          '<dt>Rule</dt><dd>' + esc(event.rule_id) + ' (' + esc(event.rule_type) + ')</dd>' +
          '<dt>Model</dt><dd>' + esc(event.model_id || '—') + ' • config v' + esc(event.config_version !== null && event.config_version !== undefined ? event.config_version : '—') + '</dd>' +
          '<dt>Reason</dt><dd>' + esc(event.reason || '—') + '</dd>' +
          '</dl>';
        html += '<div><strong class="small muted">Metrics</strong><pre class="code">' + esc(JSON.stringify(event.metrics || {}, null, 2)) + '</pre></div>';
        html += '<div><strong class="small muted">Subjects</strong><pre class="code">' + esc(JSON.stringify(event.subjects || [], null, 2)) + '</pre></div>';
        if (can('operator')) {
          html += '<div class="card" style="background:var(--bg-soft)"><h3>Operator verdict</h3>' +
            '<div class="form-grid">' +
            '<label>Verdict <select id="fb-verdict"><option value="confirmed"' + (event.operator_status === 'confirmed' ? ' selected' : '') + '>confirmed</option><option value="false_positive"' + (event.operator_status === 'false_positive' ? ' selected' : '') + '>false_positive</option><option value="authorized"' + (event.operator_status === 'authorized' ? ' selected' : '') + '>authorized</option><option value="uncertain"' + (event.operator_status === 'uncertain' ? ' selected' : '') + '>uncertain</option></select></label>' +
            '<label>Note <input id="fb-note" maxlength="300" placeholder="optional note"></label>' +
            '<div class="span-all btn-row"><button type="button" class="btn primary small" id="fb-submit">Save verdict</button></div>' +
            '</div></div>';
        }
        var feedback = event.feedback || [];
        html += '<div><strong class="small muted">Feedback history</strong>';
        if (feedback.length === 0) { html += '<p class="muted small">No feedback recorded yet.</p>'; }
        else {
          html += '<div class="table-wrap"><table><thead><tr><th>When</th><th>Verdict</th><th>Actor</th><th>Note</th></tr></thead><tbody>' +
            feedback.map(function (item) {
              return '<tr><td class="small nowrap">' + esc(fmtTime(item.created_at_utc)) + '</td><td>' + esc(item.verdict) + '</td><td>' + esc(item.actor) + '</td><td>' + esc(item.note || '') + '</td></tr>';
            }).join('') + '</tbody></table></div>';
        }
        html += '</div></div>';
        detailEl.innerHTML = html;
        var submit = $('fb-submit');
        if (submit) {
          submit.addEventListener('click', async function () {
            submit.disabled = true;
            try {
              await api('POST', '/api/events/' + encodeURIComponent(eventId) + '/feedback', { verdict: $('fb-verdict').value, note: $('fb-note').value.trim() });
              toast('Verdict saved');
              await loadList();
              await loadDetail(eventId);
            } catch (err) {
              toast(err.message, true);
              submit.disabled = false;
            }
          });
        }
      } catch (err) {
        detailEl.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>';
      }
    }

    function readFilters() {
      state.events.filters = {
        camera: $('ev-camera').value,
        severity: $('ev-severity').value,
        status: $('ev-status').value,
        from: $('ev-from').value,
        to: $('ev-to').value
      };
    }
    $('ev-search').addEventListener('click', function () { readFilters(); loadList(); });
    $('ev-clear').addEventListener('click', function () {
      state.events.filters = {};
      $('ev-camera').value = '';
      $('ev-severity').value = '';
      $('ev-status').value = '';
      $('ev-from').value = '';
      $('ev-to').value = '';
      loadList();
    });
    await loadList();
    if (state.events.selectedId) { await loadDetail(state.events.selectedId); }
  }

  // ---------------------------------------------------------------------------
  // Users page
  // ---------------------------------------------------------------------------
  async function renderUsers(container) {
    async function load() {
      var data = await api('GET', '/api/users');
      state.userList = data.users || [];
      var html = '<div class="card"><div class="section-title"><h2>Users</h2></div><div class="table-wrap"><table><thead><tr><th>Id</th><th>Username</th><th>Role</th><th>Created</th><th>Last login</th><th></th></tr></thead><tbody>';
      state.userList.forEach(function (user) {
        html += '<tr data-user="' + user.id + '"><td>' + user.id + '</td><td><strong>' + esc(user.username) + '</strong></td>' +
          '<td><select data-user-role="' + user.id + '" style="width:auto">' + ['admin', 'operator', 'viewer'].map(function (r) { return '<option value="' + r + '"' + (user.role === r ? ' selected' : '') + '>' + r + '</option>'; }).join('') + '</select></td>' +
          '<td class="small">' + esc(fmtTime(user.created_at_utc)) + '</td><td class="small">' + esc(user.last_login_at_utc ? fmtTime(user.last_login_at_utc) : '—') + '</td>' +
          '<td class="right nowrap"><button type="button" class="btn small" data-user-save="' + user.id + '">Save role</button> ' +
          '<button type="button" class="btn small" data-user-pass="' + user.id + '">Set password</button> ' +
          '<button type="button" class="btn small danger" data-user-delete="' + user.id + '">Delete</button></td></tr>';
      });
      html += '</tbody></table></div></div>' +
        '<div class="card"><h2>Add user</h2><div class="form-grid">' +
        '<label>Username <input id="nu-username" autocomplete="off"></label>' +
        '<label>Password (min 10 characters) <input id="nu-password" type="password" autocomplete="new-password"></label>' +
        '<label>Role <select id="nu-role"><option value="viewer">viewer</option><option value="operator">operator</option><option value="admin">admin</option></select></label>' +
        '<div class="span-all btn-row"><button type="button" class="btn primary small" id="nu-create">Create user</button></div>' +
        '</div><p class="muted small">Operators (guards) land in the Guard Co-Pilot view. Viewers have read-only access.</p></div>';
      container.innerHTML = html;
      container.querySelectorAll('[data-user-save]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var id = button.dataset.userSave;
          var role = container.querySelector('[data-user-role="' + id + '"]').value;
          try {
            await api('PATCH', '/api/users/' + id, { role: role });
            toast('Role updated for user ' + id);
            await load();
          } catch (err) { toast(err.message, true); }
        });
      });
      container.querySelectorAll('[data-user-pass]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var id = button.dataset.userPass;
          var password = await promptDialog('New password (at least 10 characters):', { title: 'Set password', inputType: 'password', okLabel: 'Update password' });
          if (!password) { return; }
          try {
            await api('PATCH', '/api/users/' + id, { password: password });
            toast('Password updated — existing sessions were revoked');
            await load();
          } catch (err) { toast(err.message, true); }
        });
      });
      container.querySelectorAll('[data-user-delete]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var id = button.dataset.userDelete;
          if (!(await confirmDialog('Delete user ' + id + '? Their sessions will be revoked.', { title: 'Delete user', okLabel: 'Delete user', danger: true }))) { return; }
          try {
            await api('DELETE', '/api/users/' + id);
            toast('User deleted');
            await load();
          } catch (err) { toast(err.message, true); }
        });
      });
      $('nu-create').addEventListener('click', async function () {
        try {
          await api('POST', '/api/users', { username: $('nu-username').value.trim(), password: $('nu-password').value, role: $('nu-role').value });
          toast('User created');
          await load();
        } catch (err) { toast(err.message, true); }
      });
    }
    await load();
  }

  // ---------------------------------------------------------------------------
  // System & backup page
  // ---------------------------------------------------------------------------
  async function downloadFrom(path, fallbackName) {
    var response = await fetch(path, { credentials: 'same-origin' });
    if (!response.ok) {
      var message = 'Download failed (' + response.status + ')';
      try { var data = await response.json(); if (data && data.error && data.error.message) { message = data.error.message; } } catch (err) { /* ignore */ }
      throw new Error(message);
    }
    var blob = await response.blob();
    var disposition = response.headers.get('Content-Disposition') || '';
    var match = /filename="?([^";]+)"?/i.exec(disposition);
    var url = URL.createObjectURL(blob);
    var link = document.createElement('a');
    link.href = url;
    link.download = match ? match[1] : fallbackName;
    document.body.appendChild(link);
    link.click();
    document.body.removeChild(link);
    setTimeout(function () { URL.revokeObjectURL(url); }, 4000);
  }

  async function renderSystem(container) {
    container.innerHTML = '' +
      '<div class="grid two">' +
      '<div class="card"><div class="section-title"><h2>System health</h2><button type="button" class="btn small" id="sys-health-refresh">Refresh</button></div><div id="sys-health"><span class="muted">Loading…</span></div></div>' +
      '<div class="card"><h2>Diagnostics &amp; backup</h2>' +
      '  <div class="btn-row" style="margin-bottom:10px"><button type="button" class="btn small" id="sys-diagnostics">Download diagnostics bundle</button><button type="button" class="btn small primary" id="sys-backup">Create &amp; download backup</button></div>' +
      '  <div class="form-grid">' +
      '    <label>Restore archive (zip) — dry-run validation <input type="file" id="sys-restore-file" accept=".zip,application/zip"></label>' +
      '    <div class="span-all btn-row"><button type="button" class="btn small" id="sys-restore-run">Validate archive</button></div>' +
      '  </div><div id="sys-restore-result" style="margin-top:8px"></div>' +
      '  <p class="muted small">Restore requires stopping the service; live restore is intentionally refused.</p>' +
      '</div>' +
      '</div>' +
      '<div class="grid two">' +
      '<div class="card"><div class="section-title"><h2>Configuration history</h2><button type="button" class="btn small" id="cfg-hist-refresh">Refresh</button></div><div id="sys-history" class="table-wrap"><span class="muted">Loading…</span></div>' +
      '  <div class="btn-row" style="margin-top:10px"><button type="button" class="btn small" id="cfg-export">Export redacted config</button>' +
      '  <label class="inline" style="width:auto"><input type="file" id="cfg-import-file" accept=".json,application/json" style="padding:4px"> <button type="button" class="btn small" id="cfg-import-run">Import &amp; apply</button></label></div>' +
      '</div>' +
      '<div class="card"><h2>Logs</h2><div class="inline-fields" style="margin-bottom:8px"><label>Level <select id="log-level" style="width:auto"><option value="">All</option><option value="debug">debug+</option><option value="info">info+</option><option value="warn">warn+</option><option value="error">error+</option></select></label>' +
      '<label>Lines <input id="log-limit" type="number" min="1" max="2000" value="100" style="width:90px"></label><button type="button" class="btn small" id="log-refresh">Refresh</button></div><div id="sys-logs" style="max-height:320px;overflow:auto"><span class="muted">Loading…</span></div></div>' +
      '</div>' +
      '<div class="card"><div class="section-title"><h2>System notices</h2><button type="button" class="btn small" id="sys-events-refresh">Refresh</button></div><div id="sys-events" class="table-wrap"><span class="muted">Loading…</span></div></div>' +
      '<div class="card"><div class="section-title"><h2>Metrics</h2><button type="button" class="btn small" id="metrics-refresh">Load metrics</button></div><pre class="code" id="sys-metrics">Click “Load metrics”.</pre></div>';

    async function loadHealth() {
      var box = $('sys-health');
      try {
        var health = await api('GET', '/api/system/health');
        var comp = health.components || {};
        box.innerHTML = '<dl class="kv">' +
          '<dt>Status</dt><dd><span class="badge ' + (health.status === 'ok' ? 'good' : 'warn') + '">' + esc(health.status) + '</span></dd>' +
          '<dt>Version</dt><dd>' + esc(health.version) + '</dd>' +
          '<dt>Uptime</dt><dd>' + esc(Math.round(health.uptime_s || 0)) + ' s</dd>' +
          '<dt>Database</dt><dd>' + (comp.database && comp.database.ok ? 'ok' : 'problem') + '</dd>' +
          '<dt>Config</dt><dd>' + (comp.config && comp.config.ok ? 'ok' : 'problem') + ' • version ' + esc(comp.config ? comp.config.version : '') + '</dd>' +
          '<dt>Cameras</dt><dd>' + esc(comp.cameras ? comp.cameras.online : 0) + ' online / ' + esc(comp.cameras ? comp.cameras.total : 0) + ' enabled</dd>' +
          '<dt>Evidence codecs</dt><dd>' + esc((comp.evidence && comp.evidence.codec_chain || []).join(' → ') || '—') + '</dd>' +
          '<dt>Disk usage</dt><dd>' + (comp.evidence && comp.evidence.disk_usage_ratio !== undefined ? Math.round(comp.evidence.disk_usage_ratio * 100) + '%' : '—') + '</dd>' +
          '<dt>Process</dt><dd>' + (comp.system ? Number(comp.system.rss_mb || 0).toFixed(1) + ' MB RSS • ' + Number(comp.system.cpu_percent || 0).toFixed(1) + '% CPU' : '—') + '</dd>' +
          '<dt>Outbox pending</dt><dd>' + esc(comp.alerts ? comp.alerts.outbox_pending : '—') + '</dd>' +
          '</dl>';
      } catch (err) { box.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>'; }
    }

    async function loadHistory() {
      var box = $('sys-history');
      try {
        var data = await api('GET', '/api/config/history');
        var html = '<table><thead><tr><th>Version</th><th>Applied</th><th>Actor</th><th>Source</th><th>Note</th><th></th></tr></thead><tbody>';
        data.versions.forEach(function (v) {
          html += '<tr><td>v' + v.version + '</td><td class="small nowrap">' + esc(fmtTime(v.applied_at_utc)) + '</td><td>' + esc(v.actor) + '</td><td>' + esc(v.source) + '</td><td class="small">' + esc(v.note || '') + '</td>' +
            '<td>' + (v.version !== state.configVersion ? '<button type="button" class="btn small" data-rollback="' + v.version + '">Rollback</button>' : '<span class="muted small">current</span>') + '</td></tr>';
        });
        html += '</tbody></table>';
        box.innerHTML = html;
        box.querySelectorAll('[data-rollback]').forEach(function (button) {
          button.addEventListener('click', async function () {
            var version = button.dataset.rollback;
            if (!(await confirmDialog('Roll back to configuration version ' + version + '? This creates a new version.', { title: 'Roll back configuration', okLabel: 'Roll back' }))) { return; }
            try {
              var result = await api('POST', '/api/config/rollback/' + version, {});
              toast('Rolled back — now at version ' + result.config_version);
              await ensureConfigLoaded(true);
              await loadHistory();
              await loadHealth();
            } catch (err) { toast(err.message, true); }
          });
        });
      } catch (err) { box.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>'; }
    }

    async function loadEvents() {
      var box = $('sys-events');
      try {
        var data = await api('GET', '/api/system/events?limit=100');
        var events = data.events || [];
        if (events.length === 0) { box.innerHTML = '<span class="muted small">No system notices.</span>'; return; }
        var html = '<table><thead><tr><th>Time</th><th>Level</th><th>Component</th><th>Code</th><th>Message</th></tr></thead><tbody>';
        events.forEach(function (ev) {
          var lvl = String(ev.level || 'info');
          var cls = (lvl === 'error' || lvl === 'critical') ? 'bad' : (lvl === 'warn' ? 'warn' : '');
          html += '<tr><td class="small nowrap">' + esc(fmtTime(ev.ts_utc)) + '</td>' +
            '<td><span class="badge ' + cls + '">' + esc(lvl) + '</span></td>' +
            '<td>' + esc(ev.component || '') + '</td>' +
            '<td class="mono small">' + esc(ev.code || '') + '</td>' +
            '<td class="small">' + esc(ev.message || '') + '</td></tr>';
        });
        html += '</tbody></table>';
        box.innerHTML = html;
      } catch (err) { box.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>'; }
    }

    async function loadLogs() {
      var box = $('sys-logs');
      var level = $('log-level').value;
      var limit = $('log-limit').value || '100';
      try {
        var data = await api('GET', '/api/system/logs?limit=' + encodeURIComponent(limit) + (level ? '&level=' + encodeURIComponent(level) : ''));
        if (!data.lines || data.lines.length === 0) { box.innerHTML = '<span class="muted small">No log lines match.</span>'; return; }
        box.innerHTML = data.lines.map(function (line) {
          var lvl = String(line.level || 'info');
          return '<div class="log-line"><span class="lvl-' + esc(lvl) + '">' + esc(String(line.ts || '').slice(11, 19)) + ' ' + esc(lvl.toUpperCase()) + '</span> <span class="muted">[' + esc(line.component || '') + ']</span> ' + esc(line.message || '') + '</div>';
        }).join('');
      } catch (err) { box.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>'; }
    }

    $('sys-health-refresh').addEventListener('click', loadHealth);
    $('cfg-hist-refresh').addEventListener('click', loadHistory);
    $('sys-events-refresh').addEventListener('click', loadEvents);
    $('log-refresh').addEventListener('click', loadLogs);
    $('log-level').addEventListener('change', loadLogs);
    $('metrics-refresh').addEventListener('click', async function () {
      try {
        var data = await api('GET', '/api/metrics');
        $('sys-metrics').textContent = JSON.stringify(data.metrics, null, 2);
      } catch (err) { toast(err.message, true); }
    });
    $('sys-diagnostics').addEventListener('click', async function () {
      try { await downloadFrom('/api/system/diagnostics', 'sentinel-diagnostics.zip'); } catch (err) { toast(err.message, true); }
    });
    $('sys-backup').addEventListener('click', async function () {
      try {
        var result = await api('POST', '/api/system/backup', {}, { blob: true });
        var url = URL.createObjectURL(result.blob);
        var link = document.createElement('a');
        link.href = url;
        link.download = 'sentinel-backup.zip';
        document.body.appendChild(link);
        link.click();
        document.body.removeChild(link);
        setTimeout(function () { URL.revokeObjectURL(url); }, 4000);
        toast('Backup archive downloaded');
      } catch (err) { toast(err.message, true); }
    });
    $('sys-restore-run').addEventListener('click', async function () {
      var input = $('sys-restore-file');
      var box = $('sys-restore-result');
      if (!input.files || input.files.length === 0) { box.innerHTML = '<div class="form-error">Choose a backup zip file first.</div>'; return; }
      try {
        var buffer = await input.files[0].arrayBuffer();
        var requestHeaders = { 'X-CSRF-Token': state.csrf, 'Content-Type': 'application/zip' };
        var response = await fetch('/api/system/restore?dry_run=1', { method: 'POST', credentials: 'same-origin', headers: requestHeaders, body: buffer });
        var data = await response.json();
        if (!response.ok) {
          box.innerHTML = '<div class="form-error">' + esc(data && data.error ? data.error.message : 'Archive validation failed') + '</div>';
          return;
        }
        box.innerHTML = '<div class="form-ok">Archive is valid (' + data.files.length + ' files). ' + esc(data.note || '') + '</div>';
      } catch (err) { box.innerHTML = '<div class="form-error">' + esc(err.message) + '</div>'; }
    });
    $('cfg-export').addEventListener('click', async function () {
      try { await downloadFrom('/api/config/export', 'sentinel-config-redacted.json'); } catch (err) { toast(err.message, true); }
    });
    $('cfg-import-run').addEventListener('click', async function () {
      var input = $('cfg-import-file');
      if (!input.files || input.files.length === 0) { toast('Choose a JSON config file first', true); return; }
      try {
        var text = await input.files[0].text();
        var parsed = JSON.parse(text);
        var result = await api('POST', '/api/config/import', parsed);
        toast('Configuration imported — version ' + result.config_version);
        await ensureConfigLoaded(true);
        await loadHistory();
        await loadHealth();
      } catch (err) {
        if (err.data && err.data.errors) {
          toast('Import validation failed: ' + (err.data.errors[0] ? err.data.errors[0].path + ' — ' + err.data.errors[0].message : err.message), true);
        } else {
          toast(err.message, true);
        }
      }
    });

    await Promise.all([loadHealth(), loadHistory(), loadEvents(), loadLogs()]);
    if (can('admin')) { await ensureConfigLoaded(true); }
  }

  async function renderAbout(container) {
    var info = await api('GET', '/api/system/version');
    var html = '<div class="card"><h2>Safe Sentinel</h2><dl class="kv">' +
      '<dt>Version</dt><dd>' + esc(info.version) + '</dd>' +
      '<dt>Build</dt><dd>' + esc(info.build) + '</dd>' +
      '<dt>API</dt><dd>' + esc(info.api_version) + '</dd>' +
      '<dt>Site</dt><dd>' + esc(info.site_name || '—') + ' (' + esc(info.site_timezone || '—') + ')</dd>' +
      '</dl></div>';
    html += '<div class="card"><h2>Models</h2><div class="table-wrap"><table><thead><tr><th>Id</th><th>Family</th><th>License</th><th>SHA-256</th><th>Active</th></tr></thead><tbody>' +
      (info.models || []).map(function (model) {
        return '<tr><td class="mono">' + esc(model.id) + '</td><td>' + esc(model.family) + '</td><td>' + esc(model.license) + '</td><td class="mono small">' + esc(model.sha256_prefix) + '</td><td>' + (model.active ? '<span class="badge good">active</span>' : '') + '</td></tr>';
      }).join('') + '</tbody></table></div></div>';
    html += '<div class="card"><h2>Third-party licenses</h2><ul>' + (info.licenses || []).map(function (item) { return '<li>' + esc(item) + '</li>'; }).join('') + '</ul></div>';
    container.innerHTML = html;
  }

  // Expose shared helpers for admin-config.js and diagnostics.
  window.SS = {
    state: state,
    api: api,
    esc: esc,
    clone: clone,
    fmtTime: fmtTime,
    toast: toast,
    openModal: openModal,
    closeModal: closeModal,
    configShell: configShell,
    markDirty: markDirty,
    pushConfigUndo: pushConfigUndo,
    navigate: navigate,
    confirmDialog: confirmDialog,
    promptDialog: promptDialog,
    ensureConfigLoaded: ensureConfigLoaded,
    updateConfigToolbar: updateConfigToolbar
  };

  window.addEventListener('load', function () {
    $('setup-form').addEventListener('submit', onSetupSubmit);
    $('login-form').addEventListener('submit', onLoginSubmit);
    $('logout-btn').addEventListener('click', logout);
    window.addEventListener('hashchange', function () {
      if (!state.me) { return; }
      var id = (window.location.hash || '').replace(/^#\/?/, '');
      if (id && id !== state.activePage) { navigate(id, { hash: false }); }
    });
    (async function boot() {
      try {
        var status = await api('GET', '/api/setup/status');
        if (status.setup_required) { showAuth('setup'); return; }
      } catch (err) {
        showAuth('login');
        return;
      }
      try {
        var me = await api('GET', '/api/auth/me');
        if (me.user && me.user.role === 'operator') { window.location.href = '/guard'; return; }
        await enterApp(me);
      } catch (err) {
        showAuth('login');
      }
    })();
  });
})();
