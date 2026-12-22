(function () {
  'use strict';

  var $ = function (id) { return document.getElementById(id); };

  var state = {
    me: null,
    overview: null,
    guardUi: {},
    alerts: [],
    dismissed: new Set(),
    seen: new Set(),
    firstLoad: true,
    renderedId: null,
    renderedClip: null,
    authorizing: false,
    selectedReason: '',
    busy: false,
    soundEnabled: localStorage.getItem('ss_guard_sound') === '1',
    audioCtx: null,
    pollTimer: null,
    clockTimer: null,
    clipTimer: null,
    toastTimer: null
  };

  var REASONS = ['Driver has permission', 'Scheduled maintenance', 'Known staff', 'Other'];

  function toast(message, isError) {
    var el = $('guard-toast');
    el.textContent = message;
    el.classList.toggle('error', !!isError);
    el.classList.remove('hidden');
    if (state.toastTimer) { clearTimeout(state.toastTimer); }
    state.toastTimer = setTimeout(function () { el.classList.add('hidden'); }, 3200);
  }

  async function api(method, path, body) {
    var headers = {};
    if (state.me && state.me.csrf_token && method !== 'GET') {
      headers['X-CSRF-Token'] = state.me.csrf_token;
    }
    var options = { method: method, credentials: 'same-origin', headers: headers };
    if (body !== undefined && body !== null) {
      headers['Content-Type'] = 'application/json';
      options.body = JSON.stringify(body);
    }
    var response;
    try {
      response = await fetch(path, options);
    } catch (err) {
      throw Object.assign(new Error('Cannot reach Safe Sentinel. Is the service running?'), { status: 0 });
    }
    if (response.status === 401) {
      window.location.href = '/';
      throw Object.assign(new Error('Please sign in again'), { status: 401 });
    }
    var text = await response.text();
    var data = null;
    try { data = text ? JSON.parse(text) : {}; } catch (err) { data = null; }
    if (!response.ok) {
      var message = 'Request failed';
      if (data && data.error && data.error.message) { message = data.error.message; }
      throw Object.assign(new Error(message), { status: response.status, data: data });
    }
    return data;
  }

  function updateClock() {
    var now = new Date();
    $('clock').textContent = now.toLocaleTimeString([], { hour: '2-digit', minute: '2-digit' });
  }

  function ensureAudio() {
    var Ctx = window.AudioContext || window.webkitAudioContext;
    if (!Ctx) { return null; }
    if (!state.audioCtx) {
      try { state.audioCtx = new Ctx(); } catch (err) { state.audioCtx = null; }
    }
    return state.audioCtx;
  }

  function updateSoundButton() {
    var button = $('sound-button');
    button.textContent = state.soundEnabled ? 'Sound on' : 'Enable sound';
    button.classList.toggle('active', state.soundEnabled);
  }

  async function enableSound() {
    var ctx = ensureAudio();
    if (ctx) {
      try { await ctx.resume(); } catch (err) { /* ignore */ }
    }
    state.soundEnabled = true;
    localStorage.setItem('ss_guard_sound', '1');
    updateSoundButton();
    toast('Sound enabled — a soft chime will play for new alerts');
  }

  function playChime() {
    if (!state.soundEnabled) { return; }
    var ctx = ensureAudio();
    if (!ctx) { return; }
    if (ctx.state === 'suspended') { ctx.resume().catch(function () {}); }
    var volume = Number(state.guardUi.chime_volume);
    if (!isFinite(volume)) { volume = 0.3; }
    volume = Math.min(0.5, Math.max(0.05, volume));
    var now = ctx.currentTime;
    [[660, 0], [880, 0.22]].forEach(function (pair) {
      var osc = ctx.createOscillator();
      var gain = ctx.createGain();
      osc.type = 'sine';
      osc.frequency.value = pair[0];
      var start = now + pair[1];
      gain.gain.setValueAtTime(0.0001, start);
      gain.gain.exponentialRampToValueAtTime(volume, start + 0.03);
      gain.gain.exponentialRampToValueAtTime(0.0001, start + 0.55);
      osc.connect(gain);
      gain.connect(ctx.destination);
      osc.start(start);
      osc.stop(start + 0.6);
    });
  }

  function notifyDesktop(alerts) {
    var bridge = window.SafeSentinelDesktop;
    if (!bridge || typeof bridge.notifyAlert !== 'function') { return; }
    alerts.forEach(function (alert) {
      try { bridge.notifyAlert(alert); } catch (err) { /* best effort */ }
    });
  }

  function showMessage(title, text, withLink) {
    $('all-clear').classList.add('hidden');
    $('alert-view').classList.add('hidden');
    var section = $('guard-message');
    section.textContent = '';
    var h2 = document.createElement('h2');
    h2.textContent = title;
    section.appendChild(h2);
    var p = document.createElement('p');
    p.className = 'muted';
    p.textContent = text;
    section.appendChild(p);
    if (withLink) {
      var a = document.createElement('a');
      a.href = '/';
      a.textContent = 'Open sign-in page';
      section.appendChild(a);
    }
    section.classList.remove('hidden');
  }

  function renderNotices(notices) {
    var container = $('notices');
    container.textContent = '';
    notices.forEach(function (notice) {
      var div = document.createElement('div');
      div.className = 'notice';
      div.textContent = notice.message || '';
      container.appendChild(div);
    });
  }

  function stopClipTimer() {
    if (state.clipTimer) { clearTimeout(state.clipTimer); state.clipTimer = null; }
  }

  function hideVideo() {
    stopClipTimer();
    var video = $('alert-video');
    try { video.pause(); } catch (err) { /* ignore */ }
    video.removeAttribute('src');
    try { video.load(); } catch (err) { /* ignore */ }
    video.classList.add('hidden');
    $('video-controls').classList.add('hidden');
    $('clip-pending').classList.add('hidden');
  }

  function startClipPreview(video, seconds) {
    stopClipTimer();
    if (state.guardUi.autoplay_clip === false) { return; }
    state.clipTimer = setTimeout(function () {
      try { video.pause(); } catch (err) { /* ignore */ }
    }, seconds * 1000);
  }

  function renderAlertMedia(alert) {
    hideVideo();
    var snapshot = $('alert-snapshot');
    var missing = $('alert-snapshot-missing');
    var pending = $('clip-pending');
    var controls = $('video-controls');
    missing.classList.add('hidden');
    pending.classList.add('hidden');
    controls.classList.add('hidden');

    var canPlayClip = !!alert.has_clip && (alert.clip_status === 'ready' || alert.clip_status === '');
    if (canPlayClip) {
      snapshot.classList.add('hidden');
      var video = $('alert-video');
      video.classList.remove('hidden');
      video.muted = true;
      video.currentTime = 0;
      video.src = '/api/events/' + encodeURIComponent(alert.event_id) + '/clip?t=' + Date.now();
      controls.classList.remove('hidden');
      $('video-mute').textContent = 'Unmute';
      var previewSeconds = Number(state.guardUi.clip_preview_seconds);
      if (!isFinite(previewSeconds) || previewSeconds <= 0) { previewSeconds = 10; }
      previewSeconds = Math.max(1, Math.min(30, previewSeconds));
      video.onloadedmetadata = function () { startClipPreview(video, previewSeconds); };
      video.onerror = function () {
        hideVideo();
        snapshot.classList.remove('hidden');
      };
      if (state.guardUi.autoplay_clip !== false) {
        var played = video.play();
        if (played && played.catch) { played.catch(function () { /* autoplay blocked */ }); }
      }
      return;
    }

    if (alert.has_snapshot) {
      snapshot.classList.remove('hidden');
      snapshot.onerror = function () {
        snapshot.classList.add('hidden');
        missing.classList.remove('hidden');
      };
      snapshot.src = '/api/events/' + encodeURIComponent(alert.event_id) + '/snapshot?t=' + Date.now();
    } else {
      snapshot.classList.add('hidden');
      missing.classList.remove('hidden');
    }
    if (alert.clip_status === 'pending') {
      pending.classList.remove('hidden');
    }
  }

  function currentAlert() {
    return state.alerts.length > 0 ? state.alerts[0] : null;
  }

  function setActionButtonsDisabled(disabled) {
    $('action-checked').disabled = disabled;
    $('action-authorized').disabled = disabled;
    $('authorize-confirm').disabled = disabled;
  }

  function hideAuthorizePanel() {
    state.authorizing = false;
    state.selectedReason = '';
    $('authorize-panel').classList.add('hidden');
    $('authorize-note').value = '';
    var buttons = $('reason-presets').querySelectorAll('.reason-btn');
    for (var i = 0; i < buttons.length; i++) { buttons[i].classList.remove('selected'); }
  }

  function renderAlert() {
    var alert = currentAlert();
    if (!alert) {
      hideVideo();
      $('alert-view').classList.add('hidden');
      $('all-clear').classList.remove('hidden');
      $('header-status').classList.remove('attention');
      $('header-status-text').textContent = 'All Clear';
      state.renderedId = null;
      state.renderedClip = null;
      return;
    }
    $('all-clear').classList.add('hidden');
    $('alert-view').classList.remove('hidden');
    $('header-status').classList.add('attention');
    $('header-status-text').textContent = state.alerts.length === 1
      ? '1 item needs attention'
      : state.alerts.length + ' items need attention';
    $('alert-queue').textContent = state.alerts.length > 1 ? '1 of ' + state.alerts.length : 'New alert';
    $('alert-time').textContent = alert.local_time || '';
    var severity = String(alert.severity || 'alert');
    $('alert-severity').textContent = severity;
    $('alert-severity').className = 'severity-pill ' + severity;
    $('alert-title').textContent = alert.title || 'New alert';
    $('alert-subtitle').textContent = alert.subtitle || alert.camera_name || '';
    $('alert-why').textContent = alert.why || '';

    var clipKey = String(!!alert.has_clip) + ':' + String(alert.clip_status || '');
    if (state.renderedId !== alert.event_id || state.renderedClip !== clipKey) {
      state.renderedId = alert.event_id;
      state.renderedClip = clipKey;
      hideAuthorizePanel();
      $('alert-why-box').open = false;
      renderAlertMedia(alert);
    }
  }

  function renderReasonPresets() {
    var container = $('reason-presets');
    if (container.childElementCount > 0) { return; }
    REASONS.forEach(function (reason) {
      var button = document.createElement('button');
      button.type = 'button';
      button.className = 'reason-btn';
      button.textContent = reason;
      button.addEventListener('click', function () {
        state.selectedReason = reason;
        var all = container.querySelectorAll('.reason-btn');
        for (var i = 0; i < all.length; i++) { all[i].classList.remove('selected'); }
        button.classList.add('selected');
        if (reason === 'Other') { $('authorize-note').focus(); }
      });
      container.appendChild(button);
    });
  }

  function toggleAuthorizePanel() {
    if (state.authorizing) { hideAuthorizePanel(); return; }
    if (!currentAlert()) { return; }
    state.authorizing = true;
    $('authorize-panel').classList.remove('hidden');
    renderReasonPresets();
  }

  async function submitAck(action, reasonCode, note) {
    var alert = currentAlert();
    if (!alert || state.busy) { return; }
    state.busy = true;
    setActionButtonsDisabled(true);
    try {
      var body = { action: action };
      if (reasonCode) { body.reason_code = reasonCode; }
      if (note) { body.note = note; }
      await api('POST', '/api/events/' + encodeURIComponent(alert.event_id) + '/ack', body);
      state.dismissed.add(alert.event_id);
      state.alerts.shift();
      hideAuthorizePanel();
      toast(action === 'checked' ? 'Marked as checked / handled' : 'Marked as authorized');
      renderAlert();
      pollOverview();
    } catch (err) {
      if (err.status !== 401) { toast(err.message || 'Could not save that action', true); }
    } finally {
      state.busy = false;
      setActionButtonsDisabled(false);
    }
  }

  async function pollOverview() {
    var overview;
    try {
      overview = await api('GET', '/api/guard/overview');
    } catch (err) {
      if (err.status === 403) {
        showMessage('Guard view is not available for this account',
          'Please sign in with an operator (guard) or administrator account.', true);
        if (state.pollTimer) { clearInterval(state.pollTimer); state.pollTimer = null; }
      }
      return;
    }
    state.overview = overview;
    state.guardUi = overview.guard_ui || {};
    if (overview.site_name) { $('site-name').textContent = overview.site_name; }
    var incoming = Array.isArray(overview.alerts) ? overview.alerts : [];
    var visible = incoming.filter(function (alert) { return !state.dismissed.has(alert.event_id); });
    var hasNew = false;
    var newAlerts = [];
    visible.forEach(function (alert) {
      if (!state.seen.has(alert.event_id)) {
        if (!state.firstLoad) {
          hasNew = true;
          newAlerts.push(alert);
        }
        state.seen.add(alert.event_id);
      }
    });
    state.firstLoad = false;
    state.alerts = visible;
    renderNotices(overview.notices || []);
    var cameras = overview.cameras || {};
    var total = cameras.total || 0;
    var online = cameras.online || 0;
    $('clear-watching').textContent = total > 0
      ? 'Watching ' + total + ' camera' + (total === 1 ? '' : 's') + (online < total ? ' (' + online + ' online)' : '')
      : 'No cameras are enabled yet';
    var shift = overview.shift;
    $('clear-shift').textContent = shift
      ? shift.name + ' • ' + shift.start + '–' + shift.end + ' • 0 active issues'
      : 'Quiet shift • 0 active issues';
    if (hasNew && visible.length > 0) {
      playChime();
      notifyDesktop(newAlerts);
    }
    renderAlert();
  }

  function formatHandover(summary) {
    var counts = summary.counts || {};
    var lines = [];
    lines.push('Safe Sentinel — Shift Handover');
    lines.push('Site: ' + (summary.site_name || ''));
    if (summary.shift) {
      lines.push('Shift: ' + summary.shift.name + ' (' + summary.shift.start + '–' + summary.shift.end + ')');
    } else {
      lines.push('Period: last 12 hours');
    }
    var prepared = summary.generated_at_utc ? new Date(summary.generated_at_utc) : new Date();
    lines.push('Prepared: ' + prepared.toLocaleString());
    lines.push('');
    lines.push('Alerts reviewed: ' + Math.max(0, (counts.total || 0) - (counts.unreviewed || 0)) +
      ' of ' + (counts.total || 0));
    lines.push('  Checked: ' + (counts.checked || 0) +
      ' • Authorized: ' + (counts.authorized || 0) +
      ' • Ignored: ' + (counts.ignored || 0) +
      ' • Uncertain: ' + (counts.uncertain || 0) +
      ' • Still open: ' + (counts.unreviewed || 0));
    var items = summary.unresolved_items || [];
    if (items.length === 0) {
      lines.push('Unresolved items: none');
    } else {
      lines.push('Unresolved items (' + items.length + '):');
      items.forEach(function (item) {
        lines.push('  - ' + (item.title || item.event_id) + (item.subtitle ? ' — ' + item.subtitle : ''));
      });
    }
    var byRule = summary.by_rule || [];
    if (byRule.length > 0) {
      lines.push('');
      lines.push('By rule:');
      byRule.forEach(function (entry) { lines.push('  - ' + entry.rule_id + ': ' + entry.count); });
    }
    return lines.join('\n');
  }

  async function openHandover() {
    try {
      var summary = await api('GET', '/api/guard/shift-summary');
      $('handover-text').textContent = formatHandover(summary);
      $('handover-modal').classList.remove('hidden');
    } catch (err) {
      if (err.status !== 401) { toast(err.message || 'Could not load shift summary', true); }
    }
  }

  function closeHandover() { $('handover-modal').classList.add('hidden'); }

  async function copyHandover() {
    var text = $('handover-text').textContent || '';
    try {
      if (navigator.clipboard && navigator.clipboard.writeText) {
        await navigator.clipboard.writeText(text);
        toast('Shift summary copied');
        return;
      }
    } catch (err) { /* fall through */ }
    var area = document.createElement('textarea');
    area.value = text;
    document.body.appendChild(area);
    area.select();
    try { document.execCommand('copy'); toast('Shift summary copied'); } catch (err) { toast('Copy failed', true); }
    document.body.removeChild(area);
  }

  async function logout() {
    try { await api('POST', '/api/auth/logout', {}); } catch (err) { /* ignore */ }
    window.location.href = '/';
  }

  function bindEvents() {
    $('sound-button').addEventListener('click', enableSound);
    $('handover-button').addEventListener('click', openHandover);
    $('handover-copy').addEventListener('click', copyHandover);
    $('handover-print').addEventListener('click', function () { window.print(); });
    $('handover-close').addEventListener('click', closeHandover);
    $('guard-logout').addEventListener('click', logout);
    $('action-checked').addEventListener('click', function () { submitAck('checked'); });
    $('action-authorized').addEventListener('click', toggleAuthorizePanel);
    $('authorize-cancel').addEventListener('click', hideAuthorizePanel);
    $('authorize-confirm').addEventListener('click', function () {
      if (!state.selectedReason) { toast('Choose a reason first'); return; }
      var note = ($('authorize-note').value || '').trim();
      submitAck('authorized', state.selectedReason, note);
    });
    $('video-replay').addEventListener('click', function () {
      var video = $('alert-video');
      var alert = currentAlert();
      if (!video || !alert) { return; }
      var previewSeconds = Number(state.guardUi.clip_preview_seconds);
      if (!isFinite(previewSeconds) || previewSeconds <= 0) { previewSeconds = 10; }
      video.currentTime = 0;
      var played = video.play();
      if (played && played.catch) { played.catch(function () {}); }
      startClipPreview(video, Math.max(1, Math.min(30, previewSeconds)));
    });
    $('video-mute').addEventListener('click', function () {
      var video = $('alert-video');
      video.muted = !video.muted;
      $('video-mute').textContent = video.muted ? 'Unmute' : 'Mute';
      var played = video.play();
      if (played && played.catch) { played.catch(function () {}); }
    });
    document.addEventListener('keydown', function (event) {
      var tag = (event.target && event.target.tagName) || '';
      if (tag === 'INPUT' || tag === 'TEXTAREA') { return; }
      if (event.key === 'Escape') { closeHandover(); hideAuthorizePanel(); return; }
      if ((event.key === 'a' || event.key === 'A') && currentAlert() && !state.authorizing) {
        event.preventDefault();
        submitAck('checked');
      }
    });
  }

  async function boot() {
    updateClock();
    state.clockTimer = setInterval(updateClock, 1000);
    updateSoundButton();
    try {
      state.me = await api('GET', '/api/auth/me');
    } catch (err) {
      return;
    }
    var role = state.me && state.me.user ? state.me.user.role : '';
    if (role !== 'operator' && role !== 'admin') {
      showMessage('Guard view is for operators',
        'This calm assistant screen is intended for the watchman/operator role.', true);
      return;
    }
    if (state.me.site_name) { $('site-name').textContent = state.me.site_name; }
    bindEvents();
    await pollOverview();
    state.pollTimer = setInterval(pollOverview, 3000);
  }

  boot();
})();
