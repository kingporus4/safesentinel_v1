/* Safe Sentinel global alert center: non-blocking micro popups for new alerts.
   Loaded on all operator/admin/live pages (not Guard, which has its own card).
   Polls /api/notifications, shows snapshot immediately and swaps to the clip
   when ready, without interrupting or reloading the live view. */
(function () {
  'use strict';

  if (document.body && document.body.getAttribute('data-alert-center') === 'off') {
    return;
  }

  var POLL_MS = 2500;
  var state = {
    csrf: '',
    role: '',
    meLoaded: false,
    meLoading: null,
    initialized: false,
    seen: {},
    cards: {},
    order: [],
    sound: true,
    audio: null,
    root: null,
    pollTimer: null,
    visibleLimit: 4
  };

  function loadSoundPref() {
    try {
      var stored = window.localStorage.getItem('ss_alert_sound');
      if (stored === '0') { state.sound = false; }
      if (stored === '1') { state.sound = true; }
    } catch (err) { /* storage may be disabled */ }
  }

  function saveSoundPref() {
    try { window.localStorage.setItem('ss_alert_sound', state.sound ? '1' : '0'); } catch (err) { /* ignore */ }
  }

  function ensureRoot() {
    if (state.root && document.body.contains(state.root)) { return state.root; }
    state.root = document.createElement('div');
    state.root.id = 'ss-alert-center';
    state.root.className = 'ss-alert-center';
    state.root.setAttribute('aria-live', 'polite');
    state.root.setAttribute('aria-label', 'New alerts');
    document.body.appendChild(state.root);
    return state.root;
  }

  function createNode(tag, className, text) {
    var node = document.createElement(tag);
    if (className) { node.className = className; }
    if (text !== undefined && text !== null) { node.textContent = String(text); }
    return node;
  }

  function safeTime(text) {
    if (!text) { return ''; }
    var date = new Date(text);
    if (isNaN(date.getTime())) { return String(text); }
    return date.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  }

  function playChime() {
    if (!state.sound) { return; }
    try {
      var Ctx = window.AudioContext || window.webkitAudioContext;
      if (!Ctx) { return; }
      if (!state.audio) { state.audio = new Ctx(); }
      var ctx = state.audio;
      if (ctx.state === 'suspended') { ctx.resume().catch(function () {}); }
      var now = ctx.currentTime;
      [[660, 0], [880, 0.22]].forEach(function (pair) {
        var osc = ctx.createOscillator();
        var gain = ctx.createGain();
        osc.type = 'sine';
        osc.frequency.setValueAtTime(pair[0], now + pair[1]);
        gain.gain.setValueAtTime(0.0001, now + pair[1]);
        gain.gain.exponentialRampToValueAtTime(0.12, now + pair[1] + 0.02);
        gain.gain.exponentialRampToValueAtTime(0.0001, now + pair[1] + 0.28);
        osc.connect(gain);
        gain.connect(ctx.destination);
        osc.start(now + pair[1]);
        osc.stop(now + pair[1] + 0.3);
      });
    } catch (err) { /* audio is best effort */ }
  }

  function requestJson(path, options) {
    options = options || {};
    var headers = {};
    if (options.method && options.method !== 'GET' && state.csrf) {
      headers['X-CSRF-Token'] = state.csrf;
    }
    if (options.body !== undefined) {
      headers['Content-Type'] = 'application/json';
    }
    var init = { method: options.method || 'GET', credentials: 'same-origin', headers: headers };
    if (options.body !== undefined) { init.body = JSON.stringify(options.body); }
    return fetch(path, init).then(function (response) {
      return response.text().then(function (text) {
        var data = null;
        try { data = text ? JSON.parse(text) : {}; } catch (err) { data = null; }
        if (!response.ok) {
          var message = data && data.error && data.error.message ? data.error.message : ('Request failed (' + response.status + ')');
          var error = new Error(message);
          error.status = response.status;
          throw error;
        }
        return data;
      });
    });
  }

  async function loadMe() {
    if (state.meLoaded) { return; }
    if (state.meLoading) { return state.meLoading; }
    state.meLoading = (async function () {
      try {
        var res = await fetch('/api/auth/me', { credentials: 'same-origin' });
        if (!res.ok) { return; }
        var me = await res.json();
        state.meLoaded = true;
        state.csrf = me.csrf_token || '';
        state.role = (me.user && me.user.role) || 'viewer';
      } catch (err) { /* ignore until authenticated */ } finally {
        state.meLoading = null;
      }
    })();
    return state.meLoading;
  }

  function mediaUrl(alert, kind) {
    var base = kind === 'clip' ? alert.clip_url : alert.snapshot_url;
    if (!base) {
      return '';
    }
    var sep = base.indexOf('?') >= 0 ? '&' : '?';
    return base + sep + 't=' + Date.now();
  }

  function renderMedia(card, alert) {
    var media = card.querySelector('.ss-alert-media');
    if (!media) { return; }
    var canPlayClip = !!alert.has_clip && (alert.clip_status === 'ready' || alert.clip_status === 'pending' || !alert.clip_status);
    var hasSnapshot = !!alert.has_snapshot;
    var key = String(hasSnapshot) + '|' + String(!!alert.has_clip) + '|' + String(alert.clip_status || '');
    if (card.dataset.mediaKey === key) { return; }
    card.dataset.mediaKey = key;
    media.textContent = '';

    if (canPlayClip) {
      var video = createNode('video', 'ss-alert-video');
      video.muted = true;
      video.loop = true;
      video.playsInline = true;
      video.preload = 'metadata';
      if (hasSnapshot) { video.poster = mediaUrl(alert, 'snap'); }
      video.src = mediaUrl(alert, 'clip');
      video.addEventListener('error', function () {
        video.classList.add('hidden');
        if (snap) { snap.classList.remove('hidden'); }
      });
      var snap = null;
      if (hasSnapshot) {
        snap = createNode('img', 'ss-alert-snap hidden');
        snap.alt = 'Alert snapshot';
        snap.src = mediaUrl(alert, 'snap');
      }
      media.appendChild(video);
      if (snap) { media.appendChild(snap); }
      if (alert.clip_status === 'pending' || !alert.has_clip) {
        media.appendChild(createNode('div', 'ss-alert-pending', 'Clip ready in a few seconds…'));
      }
      var played = video.play();
      if (played && played.catch) {
        played.catch(function () {
          if (snap) { snap.classList.remove('hidden'); }
        });
      }
      return;
    }
    if (hasSnapshot) {
      var img = createNode('img', 'ss-alert-snap');
      img.alt = 'Alert snapshot';
      img.src = mediaUrl(alert, 'snap');
      media.appendChild(img);
    }
    if (alert.clip_status === 'pending') {
      media.appendChild(createNode('div', 'ss-alert-pending', 'Clip ready in a few seconds…'));
    }
    if (!hasSnapshot && alert.clip_status !== 'pending') {
      media.appendChild(createNode('div', 'ss-alert-media-missing', 'Snapshot unavailable'));
    }
  }

  function actionButton(card, alert, label, action, className) {
    var button = createNode('button', 'ss-alert-action ' + className, label);
    button.type = 'button';
    button.addEventListener('click', async function () {
      button.disabled = true;
      try {
        await requestJson('/api/events/' + encodeURIComponent(alert.event_id) + '/ack', {
          method: 'POST',
          body: { action: action }
        });
        dismiss(alert.event_id);
        window.dispatchEvent(new CustomEvent('ss-alert-acked', { detail: { eventId: alert.event_id } }));
      } catch (err) {
        button.disabled = false;
        var note = card.querySelector('.ss-alert-error');
        if (note) { note.textContent = err.message || 'Could not save'; note.classList.remove('hidden'); }
      }
    });
    return button;
  }

  function buildCard(alert) {
    var card = createNode('article', 'ss-alert-card severity-' + (alert.severity || 'medium'));
    card.dataset.eventId = alert.event_id;

    var close = createNode('button', 'ss-alert-close', '×');
    close.type = 'button';
    close.setAttribute('aria-label', 'Dismiss alert');
    close.addEventListener('click', function () { dismiss(alert.event_id); });
    card.appendChild(close);

    var top = createNode('div', 'ss-alert-top');
    top.appendChild(createNode('span', 'ss-alert-severity', String(alert.severity || 'alert').toUpperCase()));
    top.appendChild(createNode('span', 'ss-alert-time', safeTime(alert.started_at_utc)));
    card.appendChild(top);

    card.appendChild(createNode('div', 'ss-alert-title', alert.title || 'New alert'));
    var sub = [alert.subtitle || alert.camera_name || '', alert.detected ? ('Detected: ' + alert.detected) : ''].filter(Boolean).join(' · ');
    card.appendChild(createNode('div', 'ss-alert-sub', sub));

    var media = createNode('div', 'ss-alert-media');
    card.appendChild(media);
    card.appendChild(createNode('div', 'ss-alert-why', alert.why || ''));

    var actions = createNode('div', 'ss-alert-actions');
    var view = createNode('button', 'ss-alert-action primary', 'View');
    view.type = 'button';
    view.addEventListener('click', function () {
      var target = '/live#event=' + encodeURIComponent(alert.event_id);
      if (window.location.pathname === '/live') {
        if (window.location.hash !== '#event=' + encodeURIComponent(alert.event_id)) {
          window.location.hash = 'event=' + encodeURIComponent(alert.event_id);
        }
        window.dispatchEvent(new CustomEvent('ss-open-event', { detail: { eventId: alert.event_id } }));
      } else {
        window.location.href = target;
      }
    });
    actions.appendChild(view);
    if (state.role === 'operator' || state.role === 'admin') {
      actions.appendChild(actionButton(card, alert, 'Checked', 'checked', 'good'));
      actions.appendChild(actionButton(card, alert, 'Authorized', 'authorized', 'ghost'));
    }
    card.appendChild(actions);
    card.appendChild(createNode('div', 'ss-alert-error hidden'));
    return card;
  }

  function updateCard(card, alert) {
    card.className = 'ss-alert-card severity-' + (alert.severity || 'medium');
    var title = card.querySelector('.ss-alert-title');
    if (title) { title.textContent = alert.title || 'New alert'; }
    var sub = card.querySelector('.ss-alert-sub');
    if (sub) {
      var text = [alert.subtitle || alert.camera_name || '', alert.detected ? ('Detected: ' + alert.detected) : ''].filter(Boolean).join(' · ');
      sub.textContent = text;
    }
    var why = card.querySelector('.ss-alert-why');
    if (why) { why.textContent = alert.why || ''; }
    renderMedia(card, alert);
  }

  function showCard(alert) {
    var root = ensureRoot();
    if (state.cards[alert.event_id]) {
      updateCard(state.cards[alert.event_id], alert);
      return;
    }
    var card = buildCard(alert);
    state.cards[alert.event_id] = card;
    state.order.push(alert.event_id);
    renderMedia(card, alert);
    root.insertBefore(card, root.firstChild);
    while (state.order.length > state.visibleLimit) {
      var oldest = state.order.shift();
      dismiss(oldest);
    }
    window.requestAnimationFrame(function () { card.classList.add('show'); });
  }

  function dismiss(eventId) {
    var card = state.cards[eventId];
    if (card && card.parentNode) { card.parentNode.removeChild(card); }
    delete state.cards[eventId];
    state.order = state.order.filter(function (id) { return id !== eventId; });
  }

  function authScreenVisible() {
    var auth = document.getElementById('auth-screen');
    if (!auth) { return false; }
    var app = document.getElementById('app');
    return !auth.classList.contains('hidden') || !app || app.classList.contains('hidden');
  }

  function wizardPageActive() {
    return !!(window.SS && window.SS.state && window.SS.state.activePage === 'setup');
  }

  async function poll() {
    if (authScreenVisible() || wizardPageActive()) {
      state.meLoaded = false;
      state.csrf = '';
      state.role = '';
      state.order.slice().forEach(function (id) { dismiss(id); });
      return;
    }
    try {
      var response = await fetch('/api/notifications', { credentials: 'same-origin' });
      if (response.status === 401) {
        state.meLoaded = false;
        state.csrf = '';
        state.role = '';
        return;
      }
      if (!response.ok) { return; }
      var data = await response.json();
      await loadMe();
      var alerts = Array.isArray(data.alerts) ? data.alerts : [];
      var firstLoad = !state.initialized;
      var fresh = [];
      alerts.forEach(function (alert) {
        if (!alert || !alert.event_id) { return; }
        if (!state.seen[alert.event_id]) {
          state.seen[alert.event_id] = true;
          if (!firstLoad) { fresh.push(alert); }
        } else if (state.cards[alert.event_id]) {
          updateCard(state.cards[alert.event_id], alert);
        }
      });
      state.initialized = true;
      fresh.reverse().forEach(function (alert) {
        showCard(alert);
        if (window.SafeSentinelDesktop && typeof window.SafeSentinelDesktop.notifyAlert === 'function') {
          try { window.SafeSentinelDesktop.notifyAlert(alert); } catch (err) { /* ignore */ }
        }
      });
      if (fresh.length > 0) { playChime(); }
    } catch (err) {
      /* transient network/auth errors are retried on the next poll */
    }
  }

  function boot() {
    loadSoundPref();
    ensureRoot();
    poll();
    state.pollTimer = window.setInterval(poll, POLL_MS);
  }

  window.SSAlerts = {
    refresh: poll,
    dismiss: dismiss,
    setSoundEnabled: function (enabled) { state.sound = !!enabled; saveSoundPref(); if (state.sound) { playChime(); } },
    soundEnabled: function () { return state.sound; }
  };

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', boot);
  } else {
    boot();
  }
})();
