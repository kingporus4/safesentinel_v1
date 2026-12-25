/* Safe Sentinel client-friendly Live Overview.
   Polls /api/live/overview for cameras + plain alerts, keeps camera previews
   updating continuously, and opens a plain-language event detail modal. */
(function () {
  'use strict';

  var state = {
    me: null,
    csrf: '',
    role: '',
    overview: null,
    cameraKey: '',
    listKey: '',
    previewUrls: {},
    previewBusy: {},
    previewWaiting: {},
    overviewTimer: null,
    previewTimer: null,
    clockTimer: null,
    modalEventId: null,
    modalEvent: null,
    modalCard: null,
    modalTimer: null,
    modalKey: '',
    lastOverviewOk: false
  };

  function $(id) { return document.getElementById(id); }

  function el(tag, className, text) {
    var node = document.createElement(tag);
    if (className) { node.className = className; }
    if (text !== undefined && text !== null) { node.textContent = String(text); }
    return node;
  }

  function clear(node) {
    while (node && node.firstChild) { node.removeChild(node.firstChild); }
  }

  function formatTime(utc) {
    if (!utc) { return '—'; }
    var date = new Date(utc);
    if (isNaN(date.getTime())) { return String(utc); }
    return date.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  }

  function formatDateTime(utc) {
    if (!utc) { return '—'; }
    var date = new Date(utc);
    if (isNaN(date.getTime())) { return String(utc); }
    return date.toLocaleString([], { month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit', second: '2-digit' });
  }

  function capitalize(text) {
    text = String(text || '');
    return text ? text.charAt(0).toUpperCase() + text.slice(1) : '';
  }

  function getJson(path) {
    return fetch(path, { credentials: 'same-origin', cache: 'no-store' }).then(function (response) {
      if (response.status === 401) {
        window.location.href = '/';
        throw new Error('Session expired');
      }
      if (!response.ok) { throw new Error('Request failed (' + response.status + ')'); }
      return response.json();
    });
  }

  function sendJson(method, path, body) {
    return fetch(path, {
      method: method,
      credentials: 'same-origin',
      headers: { 'Content-Type': 'application/json', 'X-CSRF-Token': state.csrf },
      body: JSON.stringify(body || {})
    }).then(function (response) {
      return response.text().then(function (text) {
        var data = null;
        try { data = text ? JSON.parse(text) : {}; } catch (err) { data = null; }
        if (!response.ok) {
          var message = data && data.error && data.error.message ? data.error.message : ('Request failed (' + response.status + ')');
          throw new Error(message);
        }
        return data;
      });
    });
  }

  function updateClock() {
    var now = new Date();
    $('live-clock').textContent = now.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  }

  function cardForEvent(eventId) {
    var overview = state.overview || {};
    var pools = [overview.alerts || [], overview.recent_events || []];
    for (var p = 0; p < pools.length; p++) {
      for (var i = 0; i < pools[p].length; i++) {
        if (pools[p][i] && pools[p][i].event_id === eventId) { return pools[p][i]; }
      }
    }
    return null;
  }

  function snapshotSrc(card) {
    if (!card || !card.snapshot_url) { return ''; }
    // Event snapshots are immutable, so the same URL can stay in the browser
    // cache across list refreshes (no cache-busting query).
    return card.snapshot_url;
  }

  function makeThumb(card) {
    if (card && card.has_snapshot && card.snapshot_url) {
      var img = el('img', 'live-thumb');
      img.alt = '';
      img.loading = 'lazy';
      img.src = snapshotSrc(card);
      img.addEventListener('error', function () {
        img.replaceWith(el('div', 'live-thumb-missing', 'No picture'));
      });
      return img;
    }
    return el('div', 'live-thumb-missing', 'No picture');
  }

  function renderNotices(notices) {
    var box = $('live-notices');
    clear(box);
    (notices || []).forEach(function (notice) {
      box.appendChild(el('div', 'live-notice', notice.message || ''));
    });
  }

  function renderStatus(overview) {
    var pill = $('live-status-pill');
    var text = $('live-status-text');
    var active = Number(overview.unresolved_count || 0);
    var cameras = overview.cameras || { total: 0, online: 0 };
    pill.classList.remove('good', 'warn', 'bad');
    if (active > 0) {
      pill.classList.add('warn');
      text.textContent = active + (active === 1 ? ' alert needs attention' : ' alerts need attention');
    } else {
      pill.classList.add('good');
      text.textContent = 'All quiet · ' + Number(cameras.online || 0) + ' of ' + Number(cameras.total || 0) + ' cameras online';
    }
  }

  function makeCameraTile(camera) {
    var tile = el('article', 'live-camera');
    tile.dataset.cameraId = camera.id;
    var head = el('div', 'live-camera-head');
    head.appendChild(el('div', 'live-camera-name', camera.name || camera.id));
    var badge = el('span', 'live-camera-state', camera.state || 'unknown');
    head.appendChild(badge);
    tile.appendChild(head);

    var view = el('div', 'live-camera-view');
    var img = el('img', 'hidden');
    img.alt = (camera.name || camera.id) + ' live view';
    var placeholder = el('div', 'live-camera-placeholder', 'Waiting for live picture…');
    view.appendChild(img);
    view.appendChild(placeholder);
    tile.appendChild(view);

    var zones = el('div', 'live-camera-zones');
    (camera.zones || []).forEach(function (zone) {
      zones.appendChild(el('span', 'live-zone-chip', zone.name || zone.id));
    });
    tile.appendChild(zones);
    return tile;
  }

  function updateCameraTile(tile, camera) {
    var badge = tile.querySelector('.live-camera-state');
    if (badge) {
      var stateText = camera.state || 'unknown';
      badge.textContent = stateText === 'streaming' ? 'Live' : stateText.replace(/_/g, ' ');
      badge.classList.toggle('streaming', stateText === 'streaming');
      badge.classList.toggle('offline', stateText !== 'streaming');
    }
    var placeholder = tile.querySelector('.live-camera-placeholder');
    if (placeholder && camera.state !== 'streaming' && !tile.dataset.hasPreview) {
      placeholder.textContent = camera.state === 'unknown' ? 'Connecting…' : 'Camera offline';
    }
  }

  function renderCameras(overview) {
    var grid = $('live-cameras');
    var cameras = overview.camera_list || [];
    var meta = $('live-camera-meta');
    var online = Number((overview.cameras || {}).online || 0);
    meta.textContent = cameras.length + ' enabled · ' + online + ' online';
    var key = cameras.map(function (c) { return c.id; }).join('|');
    if (key !== state.cameraKey) {
      state.cameraKey = key;
      clear(grid);
      if (cameras.length === 0) {
        var empty = el('div', 'live-empty');
        empty.appendChild(el('div', 'live-empty-title', 'No cameras set up yet'));
        empty.appendChild(el('div', 'live-empty-sub',
          state.role === 'admin'
            ? 'Add your first camera and choose what to watch in five simple steps.'
            : 'Ask an administrator to add a camera in Guided Setup.'));
        if (state.role === 'admin') {
          var setupLink = el('a', 'btn primary', 'Open Guided Setup');
          setupLink.href = '/#setup';
          empty.appendChild(setupLink);
        }
        grid.appendChild(empty);
        return;
      }
      cameras.forEach(function (camera) { grid.appendChild(makeCameraTile(camera)); });
    }
    cameras.forEach(function (camera) {
      var tile = grid.querySelector('[data-camera-id="' + String(camera.id).replace(/"/g, '\\"') + '"]');
      if (tile) { updateCameraTile(tile, camera); }
    });
  }

  function previewTile(cameraId) {
    var grid = $('live-cameras');
    if (!grid) { return null; }
    var tiles = grid.querySelectorAll('[data-camera-id]');
    for (var i = 0; i < tiles.length; i++) {
      if (tiles[i].dataset.cameraId === cameraId) { return tiles[i]; }
    }
    return null;
  }

  async function pollPreview(camera) {
    if (state.previewBusy[camera.id]) { return; }
    if (camera.state !== 'streaming') { return; }
    state.previewBusy[camera.id] = true;
    try {
      var response = await fetch('/api/cameras/' + encodeURIComponent(camera.id) + '/preview.jpg?t=' + Date.now(), {
        credentials: 'same-origin', cache: 'no-store'
      });
      if (response.status === 401) { window.location.href = '/'; return; }
      if (!response.ok) {
        state.previewWaiting[camera.id] = true;
        return;
      }
      var blob = await response.blob();
      if (!blob || blob.size === 0) { return; }
      var url = URL.createObjectURL(blob);
      var old = state.previewUrls[camera.id];
      state.previewUrls[camera.id] = url;
      var tile = previewTile(camera.id);
      if (tile) {
        var img = tile.querySelector('img');
        var placeholder = tile.querySelector('.live-camera-placeholder');
        if (img) {
          img.src = url;
          img.classList.remove('hidden');
          tile.dataset.hasPreview = '1';
        }
        if (placeholder) { placeholder.classList.add('hidden'); }
      }
      if (old) { try { URL.revokeObjectURL(old); } catch (err) { /* ignore */ } }
      state.previewWaiting[camera.id] = false;
    } catch (err) {
      /* keep last frame or placeholder; retry on the next tick */
    } finally {
      state.previewBusy[camera.id] = false;
    }
  }

  function pollPreviews() {
    if (document.hidden) { return; }
    var overview = state.overview;
    if (!overview) { return; }
    (overview.camera_list || []).forEach(function (camera) { pollPreview(camera); });
  }

  function makeAlertItem(card, recent) {
    var item = el('button', 'live-alert-item severity-' + (card.severity || 'medium'));
    if (recent) { item.classList.add('live-recent-item'); }
    item.type = 'button';
    item.appendChild(makeThumb(card));
    var body = el('div', 'live-item-body');
    body.appendChild(el('div', 'live-item-title', card.title || 'Activity'));
    var sub = [card.subtitle || card.camera_name || '', card.detected && !recent ? ('Detected: ' + card.detected) : ''].filter(Boolean).join(' · ');
    body.appendChild(el('div', 'live-item-sub', sub));
    var foot = el('div', 'live-item-time');
    foot.appendChild(el('span', '', formatTime(card.started_at_utc)));
    if (recent) {
      var label = card.operator_status === 'confirmed' ? 'Checked'
        : card.operator_status === 'authorized' ? 'Authorized'
        : card.operator_status === 'false_positive' ? 'Ignored'
        : card.event_state === 'active' ? 'Live now' : 'Unreviewed';
      foot.appendChild(el('span', 'live-badge ' + (card.severity || ''), label));
    }
    body.appendChild(foot);
    item.appendChild(body);
    item.addEventListener('click', function () { openEvent(card.event_id); });
    return item;
  }

  function renderLists(overview) {
    var alerts = overview.alerts || [];
    $('live-alert-count').textContent = String(alerts.length);
    // Only rebuild the lists when something actually changed: rebuilding every
    // poll re-created every thumbnail and made the live page feel heavy.
    var recent = overview.recent_events || [];
    var keyParts = { a: [], r: [] };
    ['event_id', 'title', 'subtitle', 'detected', 'severity', 'operator_status', 'event_state', 'started_at_utc', 'has_snapshot'].forEach(function (field) {
      keyParts.a.push(alerts.map(function (item) { return item ? item[field] : null; }));
      keyParts.r.push(recent.map(function (item) { return item ? item[field] : null; }));
    });
    var listKey = JSON.stringify(keyParts);
    if (listKey === state.listKey) { return; }
    state.listKey = listKey;
    var alertBox = $('live-active-alerts');
    clear(alertBox);
    if (alerts.length === 0) {
      alertBox.appendChild(el('div', 'live-quiet', 'All quiet. Nothing needs your attention.'));
    } else {
      alerts.forEach(function (card) { alertBox.appendChild(makeAlertItem(card, false)); });
    }
    var recentBox = $('live-recent');
    clear(recentBox);
    if (recent.length === 0) {
      recentBox.appendChild(el('div', 'live-quiet', 'No activity yet.'));
    } else {
      recent.forEach(function (card) { recentBox.appendChild(makeAlertItem(card, true)); });
    }
  }

  async function refreshOverview() {
    if (document.hidden) { return; }
    try {
      var overview = await getJson('/api/live/overview');
      state.overview = overview;
      state.lastOverviewOk = true;
      $('live-site-name').textContent = (overview.site_name || 'Live Overview');
      renderStatus(overview);
      renderNotices(overview.notices);
      renderCameras(overview);
      renderLists(overview);
      if (state.modalEventId) { refreshModal(); }
    } catch (err) {
      state.lastOverviewOk = false;
      var pill = $('live-status-pill');
      pill.classList.remove('good', 'warn', 'bad');
      pill.classList.add('bad');
      $('live-status-text').textContent = 'Connection lost — retrying…';
    }
  }

  function detectedSummary(event) {
    var names = [];
    try {
      var subjects = event.subjects;
      if (typeof subjects === 'string') { subjects = JSON.parse(subjects); }
      if (Array.isArray(subjects)) {
        subjects.forEach(function (subject) {
          if (!subject || typeof subject !== 'object') { return; }
          var name = subject.class_name || subject['class'];
          if (name && names.indexOf(name) === -1) { names.push(String(name)); }
        });
      }
    } catch (err) { /* ignore */ }
    if (names.length === 0) { return 'Activity'; }
    return names.map(capitalize).join(', ');
  }

  function closeModal() {
    state.modalEventId = null;
    state.modalEvent = null;
    state.modalCard = null;
    state.modalKey = '';
    if (state.modalTimer) { clearInterval(state.modalTimer); state.modalTimer = null; }
    clear($('live-modal-root'));
    try {
      history.replaceState(null, '', window.location.pathname + window.location.search);
    } catch (err) { /* ignore */ }
  }

  function setModalHash(eventId) {
    try {
      history.replaceState(null, '', window.location.pathname + window.location.search + '#event=' + encodeURIComponent(eventId));
    } catch (err) { /* ignore */ }
  }

  function openEvent(eventId) {
    if (!eventId) { return; }
    state.modalEventId = eventId;
    state.modalCard = cardForEvent(eventId);
    state.modalKey = '';
    setModalHash(eventId);
    refreshModal();
    if (state.modalTimer) { clearInterval(state.modalTimer); }
    state.modalTimer = setInterval(refreshModal, 1500);
  }

  async function refreshModal() {
    var eventId = state.modalEventId;
    if (!eventId) { return; }
    try {
      var event = await getJson('/api/events/' + encodeURIComponent(eventId));
      if (state.modalEventId !== eventId) { return; }
      state.modalEvent = event;
      var card = cardForEvent(eventId) || state.modalCard;
      state.modalCard = card;
      renderModal(event, card);
    } catch (err) {
      if (state.modalEventId === eventId) {
        var root = $('live-modal-root');
        clear(root);
        var backdrop = el('div', 'live-modal-backdrop');
        var modal = el('div', 'live-modal');
        modal.appendChild(el('div', 'live-error', err.message || 'Could not load event'));
        var close = el('button', 'btn small', 'Close');
        close.type = 'button';
        close.addEventListener('click', closeModal);
        modal.appendChild(close);
        backdrop.appendChild(modal);
        backdrop.addEventListener('click', function (e) { if (e.target === backdrop) { closeModal(); } });
        root.appendChild(backdrop);
      }
    }
  }

  function renderModalMedia(container, event, card) {
    clear(container);
    var clipReady = event.has_clip && event.clip_status === 'ready';
    if (clipReady) {
      var video = el('video');
      video.controls = true;
      video.autoplay = true;
      video.muted = true;
      video.loop = true;
      video.playsInline = true;
      video.src = event.clip_url + '?t=' + Date.now();
      video.addEventListener('error', function () {
        if (event.has_snapshot && card) {
          clear(container);
          var img = el('img');
          img.alt = 'Event snapshot';
          img.src = snapshotSrc(card);
          container.appendChild(img);
        }
      });
      container.appendChild(video);
      var played = video.play();
      if (played && played.catch) { played.catch(function () {}); }
      return;
    }
    if (event.has_snapshot && card) {
      var img = el('img');
      img.alt = 'Event snapshot';
      img.src = snapshotSrc(card);
      container.appendChild(img);
    } else {
      container.appendChild(el('div', 'live-camera-placeholder', 'Snapshot unavailable'));
    }
    if (event.clip_status === 'pending') {
      container.appendChild(el('div', 'live-modal-pending', 'Clip ready in a few seconds…'));
    }
  }

  async function acknowledgeEvent(eventId, action, noteBox) {
    try {
      await sendJson('POST', '/api/events/' + encodeURIComponent(eventId) + '/ack', { action: action });
      if (window.SSAlerts && typeof window.SSAlerts.dismiss === 'function') {
        window.SSAlerts.dismiss(eventId);
      }
      window.dispatchEvent(new CustomEvent('ss-alert-acked', { detail: { eventId: eventId } }));
      closeModal();
      refreshOverview();
    } catch (err) {
      if (noteBox) { noteBox.textContent = err.message || 'Could not save'; noteBox.classList.remove('hidden'); }
    }
  }

  function renderModal(event, card) {
    var key = [eventIdOf(event), event.clip_status || '', String(!!event.has_clip), String(!!event.has_snapshot), event.event_state || '', event.operator_status || '', card ? card.title : ''].join('|');
    if (state.modalKey === key) { return; }
    state.modalKey = key;
    var root = $('live-modal-root');
    clear(root);
    var backdrop = el('div', 'live-modal-backdrop');
    var modal = el('div', 'live-modal');

    var head = el('div', 'live-modal-head');
    var heading = el('div');
    heading.appendChild(el('h2', '', (card && card.title) || detectedSummary(event) + (event.zone_name ? ' near ' + event.zone_name : '')));
    var subParts = [];
    if (event.camera_name) { subParts.push(event.camera_name); }
    if (event.zone_name) { subParts.push(event.zone_name); }
    heading.appendChild(el('div', 'muted small', subParts.join(' · ')));
    head.appendChild(heading);
    var close = el('button', 'live-modal-close', '×');
    close.type = 'button';
    close.setAttribute('aria-label', 'Close');
    close.addEventListener('click', closeModal);
    head.appendChild(close);
    modal.appendChild(head);

    var grid = el('div', 'live-modal-grid');
    var media = el('div', 'live-modal-media');
    renderModalMedia(media, event, card);
    grid.appendChild(media);

    var info = el('div', 'live-modal-info');
    var dl = el('dl');
    function kv(label, value) {
      dl.appendChild(el('dt', '', label));
      dl.appendChild(el('dd', '', value === undefined || value === null || value === '' ? '—' : value));
    }
    kv('Detected', (card && card.detected) || detectedSummary(event));
    kv('Where', [event.zone_name, event.camera_name].filter(Boolean).join(' · ') || event.camera_id);
    kv('When', formatDateTime(event.started_at_utc));
    if (event.closed_at_utc) {
      var duration = Math.max(0, Math.round((new Date(event.closed_at_utc).getTime() - new Date(event.started_at_utc).getTime()) / 1000));
      kv('Duration', duration + ' seconds');
    }
    kv('Status', (event.operator_status === 'unreviewed' ? 'Needs review' : capitalize(String(event.operator_status || '').replace('_', ' '))));
    info.appendChild(dl);

    if (card && card.why) {
      info.appendChild(el('div', 'live-modal-reason', card.why));
    }
    var errorBox = el('div', 'live-error hidden');
    if (state.role === 'operator' || state.role === 'admin') {
      var actions = el('div', 'live-modal-actions');
      var checked = el('button', 'btn primary', 'Checked / Handled');
      checked.type = 'button';
      checked.addEventListener('click', function () { acknowledgeEvent(event.event_id, 'checked', errorBox); });
      var authorized = el('button', 'btn', 'Authorized / Ignore');
      authorized.type = 'button';
      authorized.addEventListener('click', function () { acknowledgeEvent(event.event_id, 'authorized', errorBox); });
      actions.appendChild(checked);
      actions.appendChild(authorized);
      info.appendChild(actions);
    }
    info.appendChild(errorBox);
    grid.appendChild(info);
    modal.appendChild(grid);
    backdrop.appendChild(modal);
    backdrop.addEventListener('click', function (e) { if (e.target === backdrop) { closeModal(); } });
    root.appendChild(backdrop);
  }

  function eventIdOf(event) { return event && (event.event_id || event.id) || ''; }

  function bindEvents() {
    $('live-sound').addEventListener('click', function () {
      var alerts = window.SSAlerts;
      var enabled = alerts && typeof alerts.soundEnabled === 'function' ? alerts.soundEnabled() : true;
      enabled = !enabled;
      if (alerts && typeof alerts.setSoundEnabled === 'function') { alerts.setSoundEnabled(enabled); }
      $('live-sound').textContent = 'Sound: ' + (enabled ? 'On' : 'Off');
    });
    $('live-logout').addEventListener('click', async function () {
      try { await sendJson('POST', '/api/auth/logout', {}); } catch (err) { /* ignore */ }
      window.location.href = '/';
    });
    window.addEventListener('hashchange', function () {
      var match = /(?:^|[#&])event=([^&]+)/.exec(window.location.hash || '');
      var id = match ? decodeURIComponent(match[1]) : '';
      if (id && state.modalEventId !== id) { openEvent(id); }
      if (!id && state.modalEventId) { closeModal(); }
    });
    window.addEventListener('ss-open-event', function (event) {
      var id = event && event.detail && event.detail.eventId;
      if (id) { openEvent(id); }
    });
    window.addEventListener('ss-alert-acked', function () { refreshOverview(); });
    document.addEventListener('keydown', function (event) {
      if (event.key === 'Escape' && state.modalEventId) { closeModal(); }
    });
  }

  async function boot() {
    try {
      var me = await getJson('/api/auth/me');
      state.me = me;
      state.csrf = me.csrf_token || '';
      state.role = (me.user && me.user.role) || 'viewer';
      if (me.site_name) { $('live-site-name').textContent = me.site_name; }
      if (state.role === 'admin') { $('live-admin-link').classList.remove('hidden'); }
      if (state.role === 'operator') { $('live-guard-link').classList.remove('hidden'); } else { $('live-guard-link').classList.add('hidden'); }
      var sound = window.SSAlerts && typeof window.SSAlerts.soundEnabled === 'function' ? window.SSAlerts.soundEnabled() : true;
      $('live-sound').textContent = 'Sound: ' + (sound ? 'On' : 'Off');
    } catch (err) {
      return;
    }
    bindEvents();
    updateClock();
    state.clockTimer = setInterval(updateClock, 1000);
    await refreshOverview();
    state.overviewTimer = setInterval(refreshOverview, 2500);
    state.previewTimer = setInterval(pollPreviews, 1000);
    var match = /(?:^|[#&])event=([^&]+)/.exec(window.location.hash || '');
    if (match) { openEvent(decodeURIComponent(match[1])); }
  }

  window.addEventListener('beforeunload', function () {
    Object.keys(state.previewUrls).forEach(function (key) {
      try { URL.revokeObjectURL(state.previewUrls[key]); } catch (err) { /* ignore */ }
    });
  });

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', boot);
  } else {
    boot();
  }
})();
