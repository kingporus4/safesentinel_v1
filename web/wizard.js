/* Safe Sentinel guided setup wizard (admin only, first-run friendly).
   Builds a camera, work area, watch rule, schedule, clip settings and applies
   everything atomically through the existing draft/apply config lifecycle. */
(function () {
  'use strict';

  var SS = window.SS;
  if (!SS) { return; }
  var esc = SS.esc;

  var DAY_KEYS = ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'];
  var DAY_LABELS = ['Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat', 'Sun'];
  var ZONE_COLORS = ['#3da5ff', '#37c978', '#f0b429', '#b18cff', '#2fd0c9', '#ff8f4d', '#7bd389', '#f2555a'];
  var STEPS = [
    { title: 'Connect stream', hint: 'Add the camera or video file to watch' },
    { title: 'Draw work area', hint: 'Wrong place: show us where to watch' },
    { title: 'What to watch', hint: 'Wrong moment: what should trigger an alert' },
    { title: 'When to watch', hint: 'Wrong time: choose the hours that matter' },
    { title: 'Clip & start', hint: '10-second clips, on-screen popup and start watching' }
  ];

  var W = {
    container: null,
    doc: null,
    step: 0,
    busy: false,
    error: '',
    success: false,
    cameraIndex: -1,
    camera: { id: '', name: '', url: '', urlEnv: '', transport: 'tcp', width: 1280, height: 720, tested: false, snapshotUrl: '', note: '' },
    zones: [],
    activeZone: 0,
    editor: { tool: 'select', pending: [], rectStart: null, rectPreview: null, arrowStart: null, drag: null, hover: null, undo: [], redo: [], image: null, view: { x: 0, y: 0, w: 1, h: 1 } },
    rule: { classesMode: 'any', customClasses: [], trigger: 'appears', sensitivity: 'balanced', dwellSeconds: 10, parkedSeconds: 60, maxCount: 3, reclip: true },
    time: { mode: 'always', preset: 'night', days: [true, true, true, true, true, true, true], start: '22:00', end: '05:30' },
    output: { clipSeconds: 10, sound: true, channels: [] }
  };

  function $(id) { return document.getElementById(id); }

  function clone(value) { return JSON.parse(JSON.stringify(value)); }

  function slugify(text) {
    var out = String(text || '').toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_+|_+$/g, '');
    if (!out) { out = 'item'; }
    if (!/^[a-z0-9]/.test(out)) { out = 'x_' + out; }
    return out.slice(0, 48);
  }

  function uniqueId(existing, base) {
    var used = {};
    (existing || []).forEach(function (value) { used[String(value)] = true; });
    var candidate = slugify(base);
    if (candidate.length < 2) { candidate = 'item_' + candidate; }
    if (!used[candidate]) { return candidate; }
    var suffix = 2;
    while (used[candidate + '_' + suffix]) { suffix++; }
    return candidate + '_' + suffix;
  }

  function classMap() {
    var doc = W.doc || {};
    var modelId = (doc.runtime && doc.runtime.inference && doc.runtime.inference.model_id) || '';
    var cam = currentCameraDoc();
    if (cam && cam.runtime_overrides && cam.runtime_overrides.inference &&
        cam.runtime_overrides.inference.model_id) {
      modelId = cam.runtime_overrides.inference.model_id;
    }
    var entry = doc.models && modelId ? doc.models[modelId] : null;
    var names = [];
    if (entry && entry.class_map) {
      Object.keys(entry.class_map).forEach(function (key) {
        var name = entry.class_map[key];
        if (name && names.indexOf(name) === -1) { names.push(name); }
      });
    }
    if (names.length === 0) { names = ['person', 'car', 'truck', 'bus', 'motorcycle']; }
    return names;
  }

  function vehicleClasses() {
    var wanted = ['car', 'truck', 'bus', 'motorcycle'];
    var available = classMap();
    var out = wanted.filter(function (name) { return available.indexOf(name) !== -1; });
    return out.length > 0 ? out : wanted;
  }

  function currentCameraDoc() {
    if (!W.doc || !Array.isArray(W.doc.cameras) || W.cameraIndex < 0 || W.cameraIndex >= W.doc.cameras.length) {
      return null;
    }
    return W.doc.cameras[W.cameraIndex];
  }

  function activeZone() {
    if (W.activeZone < 0 || W.activeZone >= W.zones.length) { return null; }
    return W.zones[W.activeZone];
  }

  function setError(message) {
    W.error = message || '';
    var box = $('wiz-error');
    if (box) {
      box.textContent = W.error;
      box.classList.toggle('hidden', !W.error);
    }
    if (W.error) {
      try { box.scrollIntoView({ block: 'nearest', behavior: 'smooth' }); } catch (err) { /* ignore */ }
    }
  }

  function loadCameraFromDoc(index) {
    W.cameraIndex = index;
    var cam = currentCameraDoc();
    if (!cam) {
      W.camera = { id: '', name: '', url: '', urlEnv: '', transport: 'tcp', width: 1280, height: 720, tested: false, snapshotUrl: '', note: '' };
      W.zones = [];
      W.activeZone = -1;
      return;
    }
    var stream = cam.stream || {};
    var url = stream.url || '';
    var note = '';
    if (url.indexOf('***REDACTED***') !== -1) {
      url = '';
      note = 'Existing URL credentials are hidden by the API. Re-enter the full stream URL to test and update this camera.';
    }
    W.camera = {
      id: cam.id || '',
      name: cam.name || '',
      url: url,
      urlEnv: stream.url_env || '',
      transport: stream.transport === 'udp' ? 'udp' : 'tcp',
      width: Number(stream.analysis_width) || 1280,
      height: Number(stream.analysis_height) || 720,
      tested: false,
      snapshotUrl: '',
      note: note
    };
    W.zones = Array.isArray(cam.zones) ? clone(cam.zones) : [];
    W.activeZone = W.zones.length > 0 ? 0 : -1;
  }

  function ensureZone() {
    if (W.activeZone >= 0 && W.activeZone < W.zones.length) { return activeZone(); }
    var existing = W.zones.map(function (z) { return z.id; });
    var zone = {
      id: uniqueId(existing, 'area'),
      name: 'Area ' + (W.zones.length + 1),
      polygon: [],
      color: ZONE_COLORS[W.zones.length % ZONE_COLORS.length],
      severity_hint: 'high'
    };
    W.zones.push(zone);
    W.activeZone = W.zones.length - 1;
    return zone;
  }

  function pushUndo() {
    W.editor.undo.push(JSON.stringify(W.zones));
    if (W.editor.undo.length > 30) { W.editor.undo.shift(); }
    W.editor.redo = [];
  }

  async function loadDocument() {
    var configData = await SS.api('GET', '/api/config');
    var doc = clone(configData.config);
    try {
      var draft = await SS.api('GET', '/api/config/draft');
      if (draft && draft.draft) { doc = clone(draft.draft); }
    } catch (err) { /* keep effective config */ }
    if (!Array.isArray(doc.cameras)) { doc.cameras = []; }
    if (!Array.isArray(doc.schedules)) { doc.schedules = []; }
    if (!Array.isArray(doc.cameras) || doc.cameras.length === 0) { doc.cameras = []; }
    if (!doc.alert_channels || typeof doc.alert_channels !== 'object') { doc.alert_channels = {}; }
    if (!doc.site || typeof doc.site !== 'object') { doc.site = { name: 'My Site', timezone: 'UTC' }; }
    if (!doc.runtime || typeof doc.runtime !== 'object') { doc.runtime = {}; }
    if (!doc.runtime.evidence || typeof doc.runtime.evidence !== 'object') { doc.runtime.evidence = {}; }
    if (!doc.runtime.guard_ui || typeof doc.runtime.guard_ui !== 'object') { doc.runtime.guard_ui = {}; }
    W.doc = doc;
    if (doc.cameras.length > 0) {
      loadCameraFromDoc(0);
      W.camera.tested = false;
    } else {
      loadCameraFromDoc(-1);
    }
  }

  // -------------------------------------------------------------------------
  // Shell / navigation
  // -------------------------------------------------------------------------
  async function render(container) {
    stopAreaPreview();
    if (window.SS && window.SS.state) { window.SS.state.pageCleanup = stopAreaPreview; }
    W.container = container;
    W.error = '';
    W.success = false;
    W.step = 0;
    W.editor = { tool: 'select', pending: [], rectStart: null, rectPreview: null, arrowStart: null, drag: null, hover: null, undo: [], redo: [], image: null, view: { x: 0, y: 0, w: 1, h: 1 } };
    W.rule = { classesMode: 'any', customClasses: [], trigger: 'appears', sensitivity: 'balanced', dwellSeconds: 10, parkedSeconds: 60, maxCount: 3, reclip: true };
    W.time = { mode: 'always', preset: 'night', days: [true, true, true, true, true, true, true], start: '22:00', end: '05:30' };
    W.output = { clipSeconds: 10, sound: true, channels: [] };
    container.innerHTML = '<div class="card"><span class="muted">Loading guided setup…</span></div>';
    try {
      await loadDocument();
    } catch (err) {
      container.innerHTML = '<div class="card"><div class="form-error">' + esc(err.message || 'Could not load configuration') + '</div></div>';
      return;
    }
    if (!W.resizeBound) {
      W.resizeBound = true;
      window.addEventListener('resize', function () {
        if (W.step === 1 && $('wiz-canvas')) {
          setCanvasView();
          drawCanvas();
        }
      });
    }
    if (!W.keysBound) {
      W.keysBound = true;
      document.addEventListener('keydown', function (event) {
        if (W.step !== 1 || !$('wiz-canvas')) { return; }
        if (event.key === 'Escape' && (W.editor.pending.length > 0 || W.editor.arrowStart)) {
          W.editor.pending = [];
          W.editor.arrowStart = null;
          W.editor.hover = null;
          W.editor.tool = 'select';
          syncZonePanel();
          drawCanvas();
          hint('Drawing cancelled.');
        }
      });
    }
    renderShell();
  }

  function renderShell() {
    var c = W.container;
    if (!c) { return; }
    var stepper = STEPS.map(function (step, index) {
      var state = index === W.step ? 'active' : (index < W.step ? 'done' : '');
      return '<button type="button" class="wiz-step ' + state + '" data-wiz-step="' + index + '"' +
        (index > W.step ? ' disabled' : '') + '>' +
        '<span class="wiz-step-num">' + (index < W.step ? '✓' : (index + 1)) + '</span>' +
        '<span class="wiz-step-text"><strong>' + esc(step.title) + '</strong><small>' + esc(step.hint) + '</small></span></button>';
    }).join('');
    c.innerHTML =
      '<div class="wiz-shell">' +
      '  <div class="wiz-progress"><div class="wiz-progress-bar" style="width:' + Math.round(((W.step + 1) / STEPS.length) * 100) + '%"></div></div>' +
      '  <div class="wiz-stepper">' + stepper + '</div>' +
      '  <div class="wiz-body" id="wiz-body"></div>' +
      '  <div id="wiz-error" class="form-error hidden"></div>' +
      '  <div class="wiz-footer">' +
      '    <button type="button" class="btn ghost" id="wiz-back"' + (W.step === 0 ? ' disabled' : '') + '>Back</button>' +
      '    <span class="muted small wiz-footer-note">' + esc(wizardFooterNote()) + '</span>' +
      '    <span class="wiz-footer-spacer"></span>' +
      '    <a class="btn ghost small" href="#dashboard" data-wiz-skip>Skip to advanced</a>' +
      (W.step < STEPS.length - 1
        ? '<button type="button" class="btn primary" id="wiz-next">' +
        (W.step === 0 && (!W.camera.tested || !W.camera.snapshotUrl) ? 'Test stream &amp; continue' : 'Next') + '</button>'
        : '<button type="button" class="btn primary" id="wiz-apply"' + (W.busy ? ' disabled' : '') + '>' + (W.busy ? 'Applying…' : 'Start watching') + '</button>') +
      '  </div>' +
      '</div>';
    var stepButtons = c.querySelectorAll('[data-wiz-step]');
    stepButtons.forEach(function (button) {
      button.addEventListener('click', function () {
        var target = Number(button.dataset.wizStep);
        if (!isNaN(target) && target <= W.step) { W.step = target; setError(''); renderShell(); }
      });
    });
    var skip = c.querySelector('[data-wiz-skip]');
    if (skip) {
      skip.addEventListener('click', function (event) {
        event.preventDefault();
        SS.navigate('dashboard');
      });
    }
    var back = $('wiz-back');
    if (back) {
      back.addEventListener('click', function () {
        if (W.step > 0) { W.step--; setError(''); renderShell(); }
      });
    }
    var next = $('wiz-next');
    if (next) { next.addEventListener('click', function () { goNext(); }); }
    var apply = $('wiz-apply');
    if (apply) { apply.addEventListener('click', function () { applyWizard(); }); }
    renderStep();
  }

  function wizardFooterNote() {
    if (W.step === 0) { return 'Step 1 of 5 · Your stream stays local to this computer'; }
    if (W.step === 1) { return 'Step 2 of 5 · Click to draw, drag corners to adjust'; }
    if (W.step === 2) { return 'Step 3 of 5 · Detection is class-agnostic by default'; }
    if (W.step === 3) { return 'Step 4 of 5 · Times use ' + ((W.doc.site && W.doc.site.timezone) || 'UTC'); }
    return 'Step 5 of 5 · Review and start watching';
  }

  async function goNext() {
    setError('');
    try {
      if (W.step === 0) {
        // One-click flow: pressing Next tests the stream automatically if the
        // user hasn't pressed "Test stream" yet, then advances on success.
        if (!W.camera.tested || !W.camera.snapshotUrl) {
          var nextBtn = $('wiz-next');
          if (nextBtn) { nextBtn.disabled = true; nextBtn.textContent = 'Testing stream…'; }
          try {
            await testCameraStream();
          } finally {
            if (nextBtn) { nextBtn.disabled = false; nextBtn.textContent = 'Next'; }
          }
          if (!W.camera.tested || !W.camera.snapshotUrl) { return; }
        }
        if (!validateCameraStep()) { return; }
      } else if (W.step === 1) {
        if (W.editor.tool === 'polygon' && W.editor.pending.length >= 3) {
          finishPendingPolygon();
          if (W.editor.pending.length > 0) {
            setError('Finish or clear the shape you are drawing, then click Next.');
            return;
          }
        } else if (W.editor.pending.length > 0) {
          setError('Place at least 3 corners to finish the area, or press Esc to cancel the current outline.');
          return;
        }
        if (!validateAreaStep()) { return; }
      } else if (W.step === 2) {
        if (!validateMomentStep()) { return; }
      } else if (W.step === 3) {
        if (!validateTimeStep()) { return; }
      }
      if (W.step < STEPS.length - 1) {
        W.step++;
        renderShell();
      }
    } catch (err) {
      setError(err.message || 'Please check this step.');
    }
  }

  function validateCameraStep() {
    if (!W.camera.name.trim()) { setError('Give this camera a short name, for example Gate 2.'); return false; }
    if (!W.camera.tested || !W.camera.snapshotUrl) {
      setError('Test the stream first so we can show a live picture for drawing your work area.');
      return false;
    }
    var doc = W.doc;
    if (W.cameraIndex < 0) {
      var ids = doc.cameras.map(function (c) { return c.id; });
      var id = uniqueId(ids, W.camera.id || W.camera.name || 'camera');
      var camera = {
        id: id,
        name: W.camera.name.trim(),
        enabled: true,
        stream: { url: W.camera.url.trim(), transport: W.camera.transport, analysis_width: W.camera.width, analysis_height: W.camera.height },
        privacy_masks: [],
        zones: [],
        rules: []
      };
      doc.cameras.push(camera);
      W.cameraIndex = doc.cameras.length - 1;
      W.camera.id = id;
      W.zones = [];
      W.activeZone = -1;
      // The shipped example camera expects an environment variable; keep it
      // out of the way when a first-time user adds their own camera instead.
      doc.cameras.forEach(function (existingCamera, index) {
        if (index === W.cameraIndex || !existingCamera || !existingCamera.stream) { return; }
        if (existingCamera.id === 'yard_cam_04' &&
            existingCamera.stream.url_env === 'SAFE_SENTINEL_CAM_YARD_04_URL' &&
            !existingCamera.stream.url) {
          existingCamera.enabled = false;
        }
      });
    } else {
      var existing = doc.cameras[W.cameraIndex];
      existing.name = W.camera.name.trim();
      existing.enabled = true;
      if (!existing.stream || typeof existing.stream !== 'object') { existing.stream = {}; }
      if (W.camera.url.trim()) {
        existing.stream.url = W.camera.url.trim();
        delete existing.stream.url_env;
      }
      existing.stream.transport = W.camera.transport;
      existing.stream.analysis_width = W.camera.width;
      existing.stream.analysis_height = W.camera.height;
      if (!Array.isArray(existing.privacy_masks)) { existing.privacy_masks = []; }
      if (!Array.isArray(existing.zones)) { existing.zones = []; }
      if (!Array.isArray(existing.rules)) { existing.rules = []; }
    }
    return true;
  }

  function validateAreaStep() {
    if (W.zones.length === 0) { setError('Draw a work area first: click “Draw area” or “Whole view”.'); return false; }
    var cam = currentCameraDoc();
    if (!cam) { setError('Camera is missing.'); return false; }
    for (var i = 0; i < W.zones.length; i++) {
      var zone = W.zones[i];
      if (!Array.isArray(zone.polygon) || zone.polygon.length < 3) {
        setError('Area “' + (zone.name || 'Area') + '” needs at least 3 corners. Click “Draw area” and place them on the picture.');
        return false;
      }
      if (Math.abs(polygonArea(zone.polygon)) < 0.0005) {
        setError('Area “' + (zone.name || 'Area') + '” is too small. Draw a larger area around the place you want to watch.');
        return false;
      }
      if (zoneSelfIntersects(zone.polygon)) {
        setError('Area “' + (zone.name || 'Area') + '” crosses itself. Undo and draw the corners in order around the edge.');
        return false;
      }
      zone.name = (zone.name || '').trim() || ('Area ' + (i + 1));
      zone.id = zone.id || uniqueId([], 'area');
      zone.color = zone.color || ZONE_COLORS[i % ZONE_COLORS.length];
    }
    if (W.activeZone < 0 || W.activeZone >= W.zones.length) { W.activeZone = 0; }
    cam.zones = clone(W.zones);
    return true;
  }

  function validateMomentStep() {
    if (W.rule.classesMode === 'custom' && W.rule.customClasses.length === 0) {
      setError('Pick at least one object type, or choose “Anything”.'); return false;
    }
    if (W.rule.trigger === 'wrongway') {
      var zone = activeZone();
      if (!zone || !zone.direction || !zone.direction.from || !zone.direction.to) {
        setError('For “Moving the wrong way”, go Back to Draw work area and use “Allowed direction” to draw an arrow showing the allowed travel direction.');
        return false;
      }
    }
    if (W.rule.trigger === 'stays' && (!isFinite(W.rule.dwellSeconds) || W.rule.dwellSeconds < 1)) {
      setError('Enter how many seconds something must stay before alerting (1 or more).'); return false;
    }
    if (W.rule.trigger === 'parked' && (!isFinite(W.rule.parkedSeconds) || W.rule.parkedSeconds < 5)) {
      setError('Enter how many seconds a vehicle must stay parked before alerting (5 or more).'); return false;
    }
    if (W.rule.trigger === 'crowd' && (!isFinite(W.rule.maxCount) || W.rule.maxCount < 2)) {
      setError('Enter how many objects together should trigger the alert (2 or more).'); return false;
    }
    return true;
  }

  function validateTimeStep() {
    if (W.time.mode !== 'always') {
      var start = parseHhMm(W.time.start);
      var end = parseHhMm(W.time.end);
      if (start === null || end === null) { setError('Enter valid start and end times (HH:MM).'); return false; }
      if (start === end) { setError('Start and end times must be different.'); return false; }
      if (W.time.mode === 'custom') {
        var any = W.time.days.some(function (d) { return d; });
        if (!any) { setError('Choose at least one day of the week.'); return false; }
      } else {
        W.time.days = [true, true, true, true, true, true, true];
      }
    }
    return true;
  }

  // -------------------------------------------------------------------------
  // Step 1: camera / stream
  // -------------------------------------------------------------------------
  function renderStep() {
    var body = $('wiz-body');
    if (!body) { return; }
    if (W.step !== 1) { stopAreaPreview(); }
    if (W.success) { renderSuccess(body); return; }
    if (W.step === 0) { renderCameraStep(body); }
    else if (W.step === 1) { renderAreaStep(body); }
    else if (W.step === 2) { renderMomentStep(body); }
    else if (W.step === 3) { renderTimeStep(body); }
    else { renderReviewStep(body); }
  }

  function renderCameraStep(body) {
    var cameras = W.doc.cameras || [];
    var options = cameras.map(function (cam, index) {
      return '<option value="' + index + '"' + (index === W.cameraIndex ? ' selected' : '') + '>' + esc(cam.name || cam.id) + '</option>';
    }).join('');
    if (cameras.length === 0) {
      options = '<option value="-1" selected>New camera</option>';
    } else {
      options += '<option value="-1"' + (W.cameraIndex === -1 ? ' selected' : '') + '>+ Add a new camera</option>';
    }
    body.innerHTML =
      '<div class="wiz-card">' +
      '  <div class="wiz-card-head"><h2>Connect your camera stream</h2><p class="muted">Paste the camera RTSP sub-stream URL or a recorded video file. “Test stream” shows a picture before we go on.</p></div>' +
      '  <div class="wiz-form-grid">' +
      '    <label>Camera <select id="wiz-camera-select">' + options + '</select></label>' +
      '    <label>Camera name <input id="wiz-camera-name" value="' + esc(W.camera.name) + '" placeholder="e.g. Gate 2 - Loading Bay"></label>' +
      '    <label class="span-all">Stream URL <input id="wiz-camera-url" value="' + esc(W.camera.url) + '" placeholder="rtsp://user:password@192.168.1.50:554/Streaming/Channels/102 or C:/videos/sample.mp4" autocomplete="off"></label>' +
      '    <div class="span-all wiz-inline-note" id="wiz-camera-note">' +
             (W.camera.urlEnv
               ? 'Currently using environment variable <strong>' + esc(W.camera.urlEnv) + '</strong>. Enter a URL above to replace it, or test the current camera picture below.'
               : 'The stream URL is stored locally in the site config and never returned by the API.') +
      '    </div>' +
      '    <div class="span-all">' +
      '      <details class="wiz-advanced"><summary>Advanced stream options</summary>' +
      '        <div class="wiz-form-grid">' +
      '          <label>Transport <select id="wiz-camera-transport"><option value="tcp"' + (W.camera.transport === 'tcp' ? ' selected' : '') + '>TCP (recommended)</option><option value="udp"' + (W.camera.transport === 'udp' ? ' selected' : '') + '>UDP</option></select></label>' +
      '          <label>Picture width <input id="wiz-camera-width" type="number" min="160" max="4096" value="' + esc(W.camera.width) + '"></label>' +
      '          <label>Picture height <input id="wiz-camera-height" type="number" min="120" max="2160" value="' + esc(W.camera.height) + '"></label>' +
      '        </div>' +
      '      </details>' +
      '    </div>' +
      '  </div>' +
      '  <div class="wiz-test-row">' +
      '    <button type="button" class="btn primary" id="wiz-test-stream">Test stream</button>' +
      '    <span id="wiz-test-status" class="muted small">' + (W.camera.tested ? 'Stream tested. Picture looks good.' : 'Press Next to test the stream automatically, or test it now.') + '</span>' +
      '  </div>' +
      '  <div class="wiz-preview-box' + (W.camera.snapshotUrl ? '' : ' empty') + '" id="wiz-preview-box">' +
           (W.camera.snapshotUrl ? '<img id="wiz-preview-img" alt="Stream test picture" src="' + W.camera.snapshotUrl + '">' : '<span class="muted">The test picture will appear here.</span>') +
      '  </div>' +
      '</div>';

    $('wiz-camera-select').addEventListener('change', function () {
      var index = Number(this.value);
      W.editor.undo = [];
      W.editor.redo = [];
      loadCameraFromDoc(isNaN(index) ? -1 : index);
      setError('');
      renderShell();
    });
    $('wiz-camera-name').addEventListener('input', function () { W.camera.name = this.value; });
    $('wiz-camera-url').addEventListener('input', function () { W.camera.url = this.value; W.camera.tested = false; });
    $('wiz-camera-transport').addEventListener('change', function () { W.camera.transport = this.value; W.camera.tested = false; });
    $('wiz-camera-width').addEventListener('input', function () { W.camera.width = Math.max(160, Number(this.value) || 1280); });
    $('wiz-camera-height').addEventListener('input', function () { W.camera.height = Math.max(120, Number(this.value) || 720); });
    $('wiz-test-stream').addEventListener('click', testCameraStream);
  }

  async function testCameraStream() {
    var button = $('wiz-test-stream');
    var status = $('wiz-test-status');
    var box = $('wiz-preview-box');
    if (!button || !status) { return; }
    var url = (W.camera.url || '').trim();
    button.disabled = true;
    button.textContent = 'Testing…';
    status.textContent = 'Opening the stream…';
    setError('');
    try {
      var result;
      if (url) {
        result = await SS.api('POST', '/api/cameras/test', {
          url: url,
          transport: W.camera.transport,
          width: Math.max(160, Math.min(1920, W.camera.width)),
          height: Math.max(120, Math.min(1080, W.camera.height)),
          timeout_seconds: 12
        });
        if (!result || !result.ok) {
          throw new Error((result && result.error) || 'Could not read the stream');
        }
        W.camera.snapshotUrl = 'data:image/jpeg;base64,' + result.snapshot_base64;
        if (result.width) { W.camera.width = Number(result.width) || W.camera.width; }
        if (result.height) { W.camera.height = Number(result.height) || W.camera.height; }
      } else if (W.camera.id) {
        var snapshot = await SS.api('POST', '/api/cameras/' + encodeURIComponent(W.camera.id) + '/snapshot', null, { blob: true });
        W.camera.snapshotUrl = URL.createObjectURL(snapshot.blob);
      } else {
        throw new Error('Enter the stream URL first.');
      }
      W.camera.tested = true;
      status.textContent = 'Stream tested. Picture looks good.';
      var nextButton = $('wiz-next');
      if (nextButton && W.step === 0) { nextButton.textContent = 'Next'; }
      box.classList.remove('empty');
      box.innerHTML = '<img id="wiz-preview-img" alt="Stream test picture" src="' + W.camera.snapshotUrl + '">';
    } catch (err) {
      W.camera.tested = false;
      status.textContent = 'Test failed.';
      setError(err.message || 'Could not open the stream. Check the URL and try again.');
    } finally {
      button.disabled = false;
      button.textContent = 'Test stream';
    }
  }

  // -------------------------------------------------------------------------
  // Step 2: work area canvas editor
  // -------------------------------------------------------------------------
  function renderAreaStep(body) {
    var initialZone = activeZone();
    if (!initialZone || !Array.isArray(initialZone.polygon) || initialZone.polygon.length === 0) {
      // No outline yet: start in drawing mode so the very first click on the
      // picture places a corner (no extra toolbar click needed).
      W.editor.tool = 'polygon';
    }
    var zoneOptions = W.zones.map(function (zone, index) {
      return '<option value="' + index + '"' + (index === W.activeZone ? ' selected' : '') + '>' + esc(zone.name || ('Area ' + (index + 1))) + '</option>';
    }).join('');
    if (!zoneOptions) { zoneOptions = '<option value="-1" selected>New area</option>'; }
    body.innerHTML =
      '<div class="wiz-area-layout">' +
      '  <div class="wiz-card wiz-canvas-card">' +
      '    <div class="wiz-card-head"><h2>Draw the area to watch</h2><p class="muted">This is your <strong>wrong place</strong>. Click around the space you want to watch on the picture, drag a box, or choose Whole view. Drag any corner to fine-tune.</p></div>' +
      '    <div class="wiz-canvas-toolbar">' +
      '      <button type="button" class="btn small" data-wiz-tool="polygon">Draw area</button>' +
      '      <button type="button" class="btn small" data-wiz-tool="rect">Draw box</button>' +
      '      <button type="button" class="btn small" id="wiz-whole-view">Whole view</button>' +
      '      <button type="button" class="btn small" data-wiz-tool="arrow">Allowed direction</button>' +
      '      <button type="button" class="btn small" id="wiz-finish-poly">Finish shape</button>' +
      '      <button type="button" class="btn small ghost" id="wiz-undo">Undo</button>' +
      '      <button type="button" class="btn small ghost" id="wiz-redo">Redo</button>' +
      '      <button type="button" class="btn small ghost" id="wiz-clear">Clear</button>' +
      '    </div>' +
      '    <div class="wiz-canvas-wrap"><canvas id="wiz-canvas"></canvas></div>' +
      '    <div id="wiz-canvas-hint" class="wiz-hint muted small">Click “Draw area” to start.</div>' +
      '    <div id="wiz-preview-note" class="wiz-inline-note hidden" style="margin-top:6px">Live preview — coloured boxes show what the detector sees right now. Draw around the people or vehicles you want to watch.</div>' +
      '  </div>' +
      '  <aside class="wiz-card wiz-area-side">' +
      '    <div class="wiz-card-head"><h2>Your areas</h2><p class="muted">Give each area a short name your team will understand.</p></div>' +
      '    <label>Active area <select id="wiz-zone-select">' + zoneOptions + '</select></label>' +
      '    <label>Area name <input id="wiz-zone-name" value="' + esc(activeZone() ? activeZone().name : '') + '" placeholder="e.g. Loading Bay 2"></label>' +
      '    <div class="wiz-zone-actions">' +
      '      <button type="button" class="btn small" id="wiz-add-area">Add another area</button>' +
      '      <button type="button" class="btn small danger ghost" id="wiz-delete-area"' + (W.zones.length <= 1 ? ' disabled' : '') + '>Delete area</button>' +
      '    </div>' +
      '    <div class="wiz-help-list">' +
      '      <div><strong>Draw area</strong><span>click corners around the place; double-click or Finish shape when done.</span></div>' +
      '      <div><strong>Draw box</strong><span>drag a rectangle for a quick area.</span></div>' +
      '      <div><strong>Corners</strong><span>drag a corner to move it, drag an edge dot to add a corner, right-click a corner to remove it.</span></div>' +
      '      <div><strong>Allowed direction</strong><span>optional arrow for “moving the wrong way” alerts.</span></div>' +
      '    </div>' +
      '  </aside>' +
      '</div>';
    bindAreaControls();
    initCanvas();
  }

  function bindAreaControls() {
    var body = $('wiz-body');
    if (!body) { return; }
    body.querySelectorAll('[data-wiz-tool]').forEach(function (button) {
      button.addEventListener('click', function () {
        var tool = button.dataset.wizTool;
        setTool(tool);
      });
    });
    $('wiz-whole-view').addEventListener('click', function () {
      pushUndo();
      var zone = ensureZone();
      zone.polygon = [[0, 0], [1, 0], [1, 1], [0, 1]];
      W.editor.pending = [];
      W.editor.tool = 'select';
      syncZonePanel();
      drawCanvas();
      hint('Whole view selected. You can still adjust corners.');
    });
    $('wiz-finish-poly').addEventListener('click', finishPendingPolygon);
    $('wiz-undo').addEventListener('click', function () {
      if (W.editor.undo.length === 0) { hint('Nothing to undo.'); return; }
      W.editor.redo.push(JSON.stringify(W.zones));
      W.zones = JSON.parse(W.editor.undo.pop());
      if (W.activeZone >= W.zones.length) { W.activeZone = Math.max(0, W.zones.length - 1); }
      W.editor.pending = [];
      syncZonePanel();
      drawCanvas();
      hint('Undone.');
    });
    $('wiz-redo').addEventListener('click', function () {
      if (W.editor.redo.length === 0) { hint('Nothing to redo.'); return; }
      W.editor.undo.push(JSON.stringify(W.zones));
      W.zones = JSON.parse(W.editor.redo.pop());
      W.editor.pending = [];
      syncZonePanel();
      drawCanvas();
      hint('Redone.');
    });
    $('wiz-clear').addEventListener('click', function () {
      var zone = activeZone();
      if (!zone) { return; }
      pushUndo();
      zone.polygon = [];
      delete zone.direction;
      W.editor.pending = [];
      W.editor.tool = 'select';
      syncZonePanel();
      drawCanvas();
      hint('Area cleared. Click “Draw area” to draw again.');
    });
    $('wiz-zone-select').addEventListener('change', function () {
      var index = Number(this.value);
      if (index >= 0 && index < W.zones.length) {
        W.activeZone = index;
        W.editor.pending = [];
        W.editor.tool = 'select';
        syncZonePanel();
        drawCanvas();
        var zone = activeZone();
        hint(zone && zone.polygon && zone.polygon.length >= 3
          ? 'Drag corners to adjust. Drag an edge dot to add a corner, right-click a corner to remove it.'
          : 'Click “Draw area” and place corners around the space to watch.');
      }
    });
    $('wiz-zone-name').addEventListener('input', function () {
      var zone = activeZone();
      if (!zone) { return; }
      zone.name = this.value;
      var select = $('wiz-zone-select');
      if (select && select.options[W.activeZone]) {
        select.options[W.activeZone].text = this.value || ('Area ' + (W.activeZone + 1));
      }
      drawCanvas();
    });
    $('wiz-add-area').addEventListener('click', function () {
      pushUndo();
      W.activeZone = -1;
      ensureZone();
      W.editor.pending = [];
      W.editor.tool = 'polygon';
      syncZonePanel();
      drawCanvas();
      hint('Draw around the new area: click its corners on the picture, then double-click or click “Finish shape”.');
    });
    $('wiz-delete-area').addEventListener('click', function () {
      if (W.zones.length <= 1) { hint('Keep at least one area.'); return; }
      pushUndo();
      W.zones.splice(W.activeZone, 1);
      W.activeZone = Math.max(0, Math.min(W.activeZone, W.zones.length - 1));
      W.editor.pending = [];
      W.editor.tool = 'select';
      syncZonePanel();
      drawCanvas();
      hint('Area removed.');
    });
    bindCanvasEvents();
  }

  function syncZonePanel() {
    var select = $('wiz-zone-select');
    if (select) {
      select.innerHTML = W.zones.map(function (zone, index) {
        return '<option value="' + index + '"' + (index === W.activeZone ? ' selected' : '') + '>' + esc(zone.name || ('Area ' + (index + 1))) + '</option>';
      }).join('');
      select.value = W.activeZone >= 0 ? String(W.activeZone) : '-1';
    }
    var name = $('wiz-zone-name');
    if (name && activeZone()) { name.value = activeZone().name || ''; }
    var del = $('wiz-delete-area');
    if (del) { del.disabled = W.zones.length <= 1; }
    document.querySelectorAll('[data-wiz-tool]').forEach(function (button) {
      button.classList.toggle('active', button.dataset.wizTool === W.editor.tool);
    });
  }

  function setTool(tool) {
    W.editor.tool = tool;
    W.editor.pending = [];
    W.editor.hover = null;
    W.editor.rectStart = null;
    W.editor.rectPreview = null;
    W.editor.arrowStart = null;
    W.editor.drag = null;
    var canvas = $('wiz-canvas');
    if (canvas) { canvas.style.cursor = tool === 'select' ? 'default' : 'crosshair'; }
    syncZonePanel();
    drawCanvas();
    if (tool === 'polygon') { hint('Click on the picture to place corners around the space to watch. Click the first corner again, double-click, or press “Finish shape” to complete the outline.'); }
    else if (tool === 'rect') { hint('Press and drag on the picture to draw a rectangle.'); }
    else if (tool === 'arrow') { hint('Click where allowed movement starts, then click where it goes (one arrow per area).'); }
    else { hint('Drag corners to adjust. Drag an edge dot to add a corner, right-click a corner to remove it.'); }
  }

  function hint(text) {
    var node = $('wiz-canvas-hint');
    if (node) { node.textContent = text || ''; }
  }

  function polygonArea(points) {
    var area = 0;
    for (var i = 0, j = points.length - 1; i < points.length; j = i++) {
      area += (points[j][0] * points[i][1]) - (points[i][0] * points[j][1]);
    }
    return area / 2;
  }

  function segmentsCross(a, b, c, d) {
    function orient(p, q, r) { return (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]); }
    function onSeg(p, q, r) {
      return Math.min(p[0], q[0]) - 1e-9 <= r[0] && r[0] <= Math.max(p[0], q[0]) + 1e-9 &&
             Math.min(p[1], q[1]) - 1e-9 <= r[1] && r[1] <= Math.max(p[1], q[1]) + 1e-9;
    }
    var o1 = orient(a, b, c), o2 = orient(a, b, d), o3 = orient(c, d, a), o4 = orient(c, d, b);
    if ((o1 > 1e-12 && o2 < -1e-12 || o1 < -1e-12 && o2 > 1e-12) &&
        (o3 > 1e-12 && o4 < -1e-12 || o3 < -1e-12 && o4 > 1e-12)) { return true; }
    if (Math.abs(o1) <= 1e-12 && onSeg(a, b, c)) { return true; }
    if (Math.abs(o2) <= 1e-12 && onSeg(a, b, d)) { return true; }
    if (Math.abs(o3) <= 1e-12 && onSeg(c, d, a)) { return true; }
    if (Math.abs(o4) <= 1e-12 && onSeg(c, d, b)) { return true; }
    return false;
  }

  function zoneSelfIntersects(points) {
    var n = points.length;
    if (n < 4) { return false; }
    for (var i = 0; i < n; i++) {
      var a = points[i], b = points[(i + 1) % n];
      for (var j = i + 1; j < n; j++) {
        if (j === i || (j + 1) % n === i || j === (i + 1) % n) { continue; }
        var c = points[j], d = points[(j + 1) % n];
        if (segmentsCross(a, b, c, d)) { return true; }
      }
    }
    return false;
  }

  function pointInPolygon(points, x, y) {
    var inside = false;
    for (var i = 0, j = points.length - 1; i < points.length; j = i++) {
      var xi = points[i][0], yi = points[i][1], xj = points[j][0], yj = points[j][1];
      var intersect = ((yi > y) !== (yj > y)) && (x < (xj - xi) * (y - yi) / ((yj - yi) || 1e-12) + xi);
      if (intersect) { inside = !inside; }
    }
    return inside;
  }

  function setCanvasView() {
    var canvas = $('wiz-canvas');
    if (!canvas) { return; }
    var wrap = canvas.parentElement;
    var width = Math.max(320, wrap ? Math.floor(wrap.clientWidth) : 880);
    var aspect = 16 / 9;
    var img = W.editor.image;
    if (img && img.naturalWidth && img.naturalHeight) { aspect = img.naturalWidth / img.naturalHeight; }
    var height = Math.round(width / aspect);
    var maxH = Math.max(300, Math.round(window.innerHeight * 0.56));
    if (height > maxH) { height = maxH; }
    var dpr = window.devicePixelRatio || 1;
    canvas.style.width = width + 'px';
    canvas.style.height = height + 'px';
    canvas.width = Math.round(width * dpr);
    canvas.height = Math.round(height * dpr);
    var imgAspect = aspect;
    var drawW = width, drawH = width / imgAspect;
    if (drawH > height) { drawH = height; drawW = height * imgAspect; }
    W.editor.view = { x: (width - drawW) / 2, y: (height - drawH) / 2, w: drawW, h: drawH, dpr: dpr };
  }

  function stopAreaPreview() {
    if (W.previewTimer) { clearInterval(W.previewTimer); W.previewTimer = null; }
    if (W.previewBlobUrl) {
      try { URL.revokeObjectURL(W.previewBlobUrl); } catch (err) { /* ignore */ }
      W.previewBlobUrl = null;
    }
  }

  async function refreshAreaPreview() {
    if (W.step !== 1 || document.hidden || !$('wiz-canvas')) { return; }
    if (!W.camera.id || !W.camera.tested) { return; }
    try {
      var result = await SS.api('GET', '/api/cameras/' + encodeURIComponent(W.camera.id) + '/preview.jpg', null, { blob: true });
      var url = URL.createObjectURL(result.blob);
      var img = new Image();
      img.onload = function () {
        if (W.step !== 1 || !$('wiz-canvas')) {
          try { URL.revokeObjectURL(url); } catch (err) { /* ignore */ }
          return;
        }
        W.editor.image = img;
        if (W.previewBlobUrl) {
          try { URL.revokeObjectURL(W.previewBlobUrl); } catch (err) { /* ignore */ }
        }
        W.previewBlobUrl = url;
        var note = $('wiz-preview-note');
        if (note) { note.classList.remove('hidden'); }
        setCanvasView();
        drawCanvas();
      };
      img.onerror = function () { try { URL.revokeObjectURL(url); } catch (err) { /* ignore */ } };
      img.src = url;
    } catch (err) {
      /* preview not available yet (camera still starting) — keep the test snapshot */
    }
  }

  function startAreaLivePreview() {
    stopAreaPreview();
    if (!W.camera.id || !W.camera.tested) { return; }
    refreshAreaPreview();
    W.previewTimer = setInterval(refreshAreaPreview, 1600);
  }

  function initCanvas() {
    var canvas = $('wiz-canvas');
    if (!canvas) { return; }
    W.editor.pending = [];
    W.editor.image = null;
    if (W.camera.snapshotUrl) {
      var img = new Image();
      img.onload = function () {
        if (W.step !== 1 || !$('wiz-canvas')) { return; }
        W.editor.image = img;
        setCanvasView();
        drawCanvas();
      };
      img.onerror = function () { W.editor.image = null; setCanvasView(); drawCanvas(); };
      img.src = W.camera.snapshotUrl;
    }
    setCanvasView();
    drawCanvas();
    syncZonePanel();
    var currentZone = activeZone();
    var canvasNode = $('wiz-canvas');
    if (canvasNode) { canvasNode.style.cursor = W.editor.tool === 'select' ? 'default' : 'crosshair'; }
    if (W.editor.tool === 'polygon') {
      hint('Click on the picture to place corners around the space to watch. Click the first corner again, double-click, or press “Finish shape” when done.');
    } else if (currentZone && currentZone.polygon && currentZone.polygon.length >= 3) {
      hint('Drag corners to adjust. Drag an edge dot to add a corner, right-click a corner to remove it.');
    } else {
      hint('Click “Draw area” and place corners on the picture, or choose “Whole view”.');
    }
    startAreaLivePreview();
  }

  function toCanvasPoint(nx, ny) {
    var view = W.editor.view;
    return { x: view.x + nx * view.w, y: view.y + ny * view.h };
  }

  function eventToNormalized(event) {
    var canvas = $('wiz-canvas');
    var rect = canvas.getBoundingClientRect();
    var view = W.editor.view;
    if (!view || !view.w || !view.h) {
      return { x: 0, y: 0, inside: false, clampedX: 0, clampedY: 0 };
    }
    var x = (event.clientX - rect.left - view.x) / view.w;
    var y = (event.clientY - rect.top - view.y) / view.h;
    return { x, y, inside: x >= -0.02 && x <= 1.02 && y >= -0.02 && y <= 1.02,
             clampedX: Math.max(0, Math.min(1, x)), clampedY: Math.max(0, Math.min(1, y)) };
  }

  function eventPixels(event) {
    var canvas = $('wiz-canvas');
    var rect = canvas.getBoundingClientRect();
    return { x: event.clientX - rect.left, y: event.clientY - rect.top };
  }

  function drawCanvas() {
    var canvas = $('wiz-canvas');
    if (!canvas) { return; }
    var view = W.editor.view;
    var dpr = view.dpr || 1;
    var ctx = canvas.getContext('2d');
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, canvas.width / dpr, canvas.height / dpr);
    ctx.fillStyle = '#0a1016';
    ctx.fillRect(0, 0, canvas.width / dpr, canvas.height / dpr);
    if (W.editor.image) {
      ctx.drawImage(W.editor.image, view.x, view.y, view.w, view.h);
    } else {
      ctx.fillStyle = '#101a24';
      ctx.fillRect(view.x, view.y, view.w, view.h);
      ctx.fillStyle = '#93a4b8';
      ctx.font = '14px sans-serif';
      ctx.fillText('No picture loaded', view.x + 14, view.y + 26);
    }

    W.zones.forEach(function (zone, index) {
      var points = zone.polygon || [];
      if (points.length === 0) { return; }
      var active = index === W.activeZone;
      var color = zone.color || ZONE_COLORS[index % ZONE_COLORS.length];
      ctx.beginPath();
      points.forEach(function (point, i) {
        var p = toCanvasPoint(point[0], point[1]);
        if (i === 0) { ctx.moveTo(p.x, p.y); } else { ctx.lineTo(p.x, p.y); }
      });
      ctx.closePath();
      ctx.fillStyle = hexToRgba(color, active ? 0.22 : 0.12);
      ctx.fill();
      ctx.strokeStyle = active ? '#ffffff' : color;
      ctx.lineWidth = active ? 2.5 : 2;
      ctx.stroke();
      var cx = 0, cy = 0;
      points.forEach(function (point) { cx += point[0]; cy += point[1]; });
      var center = toCanvasPoint(cx / points.length, cy / points.length);
      ctx.fillStyle = '#ffffff';
      ctx.font = 'bold 13px sans-serif';
      ctx.textAlign = 'center';
      ctx.fillText(zone.name || ('Area ' + (index + 1)), center.x, center.y);
      ctx.textAlign = 'left';
      if (zone.direction && zone.direction.from && zone.direction.to) {
        drawArrow(ctx, zone.direction.from, zone.direction.to, '#f0b429');
      }
      if (active) {
        for (var i = 0; i < points.length; i++) {
          var p = toCanvasPoint(points[i][0], points[i][1]);
          var mid = toCanvasPoint((points[i][0] + points[(i + 1) % points.length][0]) / 2,
                                  (points[i][1] + points[(i + 1) % points.length][1]) / 2);
          ctx.beginPath();
          ctx.arc(mid.x, mid.y, 4.5, 0, Math.PI * 2);
          ctx.fillStyle = '#0f1419';
          ctx.fill();
          ctx.strokeStyle = '#9fd0ff';
          ctx.lineWidth = 1.5;
          ctx.stroke();
          ctx.beginPath();
          ctx.arc(p.x, p.y, 7, 0, Math.PI * 2);
          ctx.fillStyle = '#3da5ff';
          ctx.fill();
          ctx.strokeStyle = '#ffffff';
          ctx.lineWidth = 2;
          ctx.stroke();
        }
      }
    });

    if (W.editor.pending.length > 0) {
      var pending = W.editor.pending;
      ctx.beginPath();
      pending.forEach(function (point, i) {
        var p = toCanvasPoint(point[0], point[1]);
        if (i === 0) { ctx.moveTo(p.x, p.y); } else { ctx.lineTo(p.x, p.y); }
      });
      var hover = W.editor.hover;
      if (hover) { var hp = toCanvasPoint(hover[0], hover[1]); ctx.lineTo(hp.x, hp.y); }
      ctx.strokeStyle = '#3ecf8e';
      ctx.lineWidth = 2;
      ctx.setLineDash([6, 4]);
      ctx.stroke();
      ctx.setLineDash([]);
      pending.forEach(function (point, index) {
        var p = toCanvasPoint(point[0], point[1]);
        var closable = index === 0 && pending.length >= 3;
        ctx.beginPath();
        ctx.arc(p.x, p.y, closable ? 9 : 6, 0, Math.PI * 2);
        ctx.fillStyle = closable ? '#8bf3c8' : '#3ecf8e';
        ctx.fill();
        ctx.strokeStyle = '#ffffff';
        ctx.lineWidth = closable ? 2.5 : 1.5;
        ctx.stroke();
      });
    }
    if (W.editor.rectPreview) {
      var r = W.editor.rectPreview;
      var p1 = toCanvasPoint(Math.min(r[0][0], r[1][0]), Math.min(r[0][1], r[1][1]));
      var p2 = toCanvasPoint(Math.max(r[0][0], r[1][0]), Math.max(r[0][1], r[1][1]));
      ctx.fillStyle = 'rgba(55, 201, 120, 0.16)';
      ctx.fillRect(p1.x, p1.y, p2.x - p1.x, p2.y - p1.y);
      ctx.strokeStyle = '#37c978';
      ctx.lineWidth = 2;
      ctx.setLineDash([5, 4]);
      ctx.strokeRect(p1.x, p1.y, p2.x - p1.x, p2.y - p1.y);
      ctx.setLineDash([]);
    }
    if (W.editor.arrowStart) {
      drawArrow(ctx, W.editor.arrowStart, W.editor.hover || W.editor.arrowStart, '#fbbf24');
    }
  }

  function hexToRgba(hex, alpha) {
    var value = String(hex || '#3da5ff').replace('#', '');
    if (value.length !== 6) { return 'rgba(61,165,255,' + alpha + ')'; }
    var r = parseInt(value.slice(0, 2), 16), g = parseInt(value.slice(2, 4), 16), b = parseInt(value.slice(4, 6), 16);
    return 'rgba(' + r + ',' + g + ',' + b + ',' + alpha + ')';
  }

  function drawArrow(ctx, from, to, color) {
    var a = toCanvasPoint(from[0], from[1]);
    var b = toCanvasPoint(to[0], to[1]);
    ctx.strokeStyle = color;
    ctx.fillStyle = color;
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.moveTo(a.x, a.y);
    ctx.lineTo(b.x, b.y);
    ctx.stroke();
    var angle = Math.atan2(b.y - a.y, b.x - a.x);
    var size = 12;
    ctx.beginPath();
    ctx.moveTo(b.x, b.y);
    ctx.lineTo(b.x - size * Math.cos(angle - Math.PI / 6), b.y - size * Math.sin(angle - Math.PI / 6));
    ctx.lineTo(b.x - size * Math.cos(angle + Math.PI / 6), b.y - size * Math.sin(angle + Math.PI / 6));
    ctx.closePath();
    ctx.fill();
  }

  function finishPendingPolygon() {
    var pending = W.editor.pending;
    if (pending.length < 3) {
      hint('Place at least 3 corners, then finish the shape.');
      return false;
    }
    var rounded = pending.map(function (p) {
      return [Math.round(p[0] * 10000) / 10000, Math.round(p[1] * 10000) / 10000];
    });
    if (zoneSelfIntersects(rounded)) {
      hint('The outline crosses itself. Remove a corner (or Clear) and draw the corners in order around the edge.');
      return false;
    }
    if (Math.abs(polygonArea(rounded)) < 0.0005) {
      hint('That area is too small. Place corners around a larger space.');
      return false;
    }
    pushUndo();
    var zone = ensureZone();
    zone.polygon = rounded;
    W.editor.pending = [];
    W.editor.hover = null;
    W.editor.tool = 'select';
    var canvas = $('wiz-canvas');
    if (canvas) { canvas.style.cursor = 'default'; }
    syncZonePanel();
    drawCanvas();
    hint('Area saved. Drag corners to adjust, or click Next.');
    return true;
  }

  function hitVertex(point) {
    var zone = activeZone();
    if (!zone || !Array.isArray(zone.polygon)) { return { type: 'none' }; }
    var view = W.editor.view;
    for (var i = 0; i < zone.polygon.length; i++) {
      var p = toCanvasPoint(zone.polygon[i][0], zone.polygon[i][1]);
      if (Math.hypot(p.x - point.x, p.y - point.y) <= 13) {
        return { type: 'vertex', index: i };
      }
    }
    for (var j = 0; j < zone.polygon.length; j++) {
      var a = zone.polygon[j], b = zone.polygon[(j + 1) % zone.polygon.length];
      var mid = toCanvasPoint((a[0] + b[0]) / 2, (a[1] + b[1]) / 2);
      if (Math.hypot(mid.x - point.x, mid.y - point.y) <= 9) {
        return { type: 'midpoint', index: j };
      }
    }
    return { type: 'none' };
  }

  function bindCanvasEvents() {
    var canvas = $('wiz-canvas');
    if (!canvas) { return; }
    canvas.addEventListener('contextmenu', function (event) {
      event.preventDefault();
      var zone = activeZone();
      if (!zone || !Array.isArray(zone.polygon) || W.editor.tool !== 'select') { return; }
      var hit = hitVertex(eventPixels(event));
      if (hit.type === 'vertex' && zone.polygon.length > 3) {
        pushUndo();
        zone.polygon.splice(hit.index, 1);
        drawCanvas();
        hint('Corner removed.');
      }
    });
    canvas.addEventListener('pointerdown', function (event) {
      if (event.button !== 0) { return; }
      var n = eventToNormalized(event);
      if (!n.inside) { return; }
      var point = eventPixels(event);
      if (W.editor.tool === 'rect') {
        event.preventDefault();
        try { canvas.setPointerCapture(event.pointerId); } catch (err) { /* ignore */ }
        W.editor.rectStart = [n.clampedX, n.clampedY];
        W.editor.rectPreview = [[n.clampedX, n.clampedY], [n.clampedX, n.clampedY]];
        drawCanvas();
        return;
      }
      if (W.editor.tool === 'polygon') {
        var pending = W.editor.pending;
        if (pending.length >= 3) {
          var first = toCanvasPoint(pending[0][0], pending[0][1]);
          if (Math.hypot(first.x - point.x, first.y - point.y) <= 12) {
            finishPendingPolygon();
            return;
          }
        }
        pending.push([n.clampedX, n.clampedY]);
        W.editor.hover = [n.clampedX, n.clampedY];
        drawCanvas();
        if (pending.length < 3) {
          hint('Corner ' + pending.length + ' placed — place ' + (3 - pending.length) + ' more to outline the area.');
        } else {
          hint(pending.length + ' corners placed — click the first corner, double-click, or press “Finish shape” to complete.');
        }
        return;
      }
      if (W.editor.tool === 'arrow') {
        if (!W.editor.arrowStart) {
          W.editor.arrowStart = [n.clampedX, n.clampedY];
          W.editor.hover = [n.clampedX, n.clampedY];
          hint('Now click where the allowed direction ends.');
        } else {
          pushUndo();
          var zone = ensureZone();
          zone.direction = { from: W.editor.arrowStart, to: [n.clampedX, n.clampedY], tolerance_deg: 30 };
          W.editor.arrowStart = null;
          W.editor.hover = null;
          W.editor.tool = 'select';
          if (canvas) { canvas.style.cursor = 'default'; }
          syncZonePanel();
          hint('Allowed direction saved.');
        }
        drawCanvas();
        return;
      }
      if (W.editor.tool === 'select') {
        // Select another area if the click is inside it.
        var picked = -1;
        for (var i = W.zones.length - 1; i >= 0; i--) {
          if (Array.isArray(W.zones[i].polygon) && pointInPolygon(W.zones[i].polygon, n.clampedX, n.clampedY)) {
            picked = i;
            break;
          }
        }
        if (picked >= 0 && picked !== W.activeZone) {
          W.activeZone = picked;
          syncZonePanel();
          drawCanvas();
        }
        var hit = hitVertex(point);
        if (hit.type === 'vertex' || hit.type === 'midpoint') {
          pushUndo();
          var zone = activeZone();
          if (hit.type === 'midpoint') {
            var a = zone.polygon[hit.index], b = zone.polygon[(hit.index + 1) % zone.polygon.length];
            var insertAt = hit.index + 1;
            zone.polygon.splice(insertAt, 0, [(a[0] + b[0]) / 2, (a[1] + b[1]) / 2]);
            hit = { type: 'vertex', index: insertAt };
          }
          W.editor.drag = { index: hit.index };
          try { canvas.setPointerCapture(event.pointerId); } catch (err) { /* ignore */ }
          drawCanvas();
        }
      }
    });
    canvas.addEventListener('pointermove', function (event) {
      var n = eventToNormalized(event);
      if (W.editor.tool === 'rect' && W.editor.rectStart) {
        W.editor.rectPreview = [W.editor.rectStart, [n.clampedX, n.clampedY]];
        drawCanvas();
        return;
      }
      if (W.editor.drag) {
        var zone = activeZone();
        if (zone && zone.polygon && zone.polygon[W.editor.drag.index]) {
          zone.polygon[W.editor.drag.index] = [Math.round(n.clampedX * 10000) / 10000, Math.round(n.clampedY * 10000) / 10000];
          drawCanvas();
        }
        return;
      }
      if (!n.inside) {
        if (W.editor.hover) {
          W.editor.hover = null;
          drawCanvas();
        }
        return;
      }
      if (W.editor.tool === 'polygon' || (W.editor.tool === 'arrow' && W.editor.arrowStart)) {
        W.editor.hover = [n.clampedX, n.clampedY];
        drawCanvas();
      }
    });
    canvas.addEventListener('pointerleave', function () {
      if (W.editor.hover && !W.editor.drag && !W.editor.rectStart) {
        W.editor.hover = null;
        drawCanvas();
      }
    });
    function endPointer(event) {
      if (W.editor.tool === 'rect' && W.editor.rectStart && W.editor.rectPreview) {
        var preview = W.editor.rectPreview;
        var x1 = Math.min(preview[0][0], preview[1][0]), x2 = Math.max(preview[0][0], preview[1][0]);
        var y1 = Math.min(preview[0][1], preview[1][1]), y2 = Math.max(preview[0][1], preview[1][1]);
        W.editor.rectStart = null;
        W.editor.rectPreview = null;
        if (x2 - x1 > 0.01 && y2 - y1 > 0.01) {
          pushUndo();
          var zone = ensureZone();
          zone.polygon = [[x1, y1], [x2, y1], [x2, y2], [x1, y2]];
          W.editor.tool = 'select';
          syncZonePanel();
          hint('Area saved. Drag corners to adjust, or click Next.');
        } else {
          hint('Drag a larger rectangle to draw an area.');
        }
        drawCanvas();
      }
      if (W.editor.drag) {
        W.editor.drag = null;
        drawCanvas();
      }
      if (event && event.pointerId) { try { canvas.releasePointerCapture(event.pointerId); } catch (err) { /* ignore */ } }
    }
    canvas.addEventListener('pointerup', endPointer);
    canvas.addEventListener('pointercancel', endPointer);
    canvas.addEventListener('dblclick', function (event) {
      if (W.editor.tool !== 'polygon') { return; }
      event.preventDefault();
      var pending = W.editor.pending;
      // The second click of the double-click adds a near-duplicate corner;
      // drop it before closing the outline.
      if (pending.length >= 2) {
        var a = pending[pending.length - 1];
        var b = pending[pending.length - 2];
        if (Math.hypot(a[0] - b[0], a[1] - b[1]) < 0.03) { pending.pop(); }
      }
      if (pending.length >= 3) {
        finishPendingPolygon();
      } else {
        hint('Place at least 3 corners, then double-click or click “Finish shape”.');
      }
    });
  }

  // -------------------------------------------------------------------------
  // Step 3: what to watch (wrong moment)
  // -------------------------------------------------------------------------
  function renderMomentStep(body) {
    var classes = classMap();
    var zone = activeZone();
    var vehicles = vehicleClasses();
    var classCards =
      classChoice('any', 'Anything that moves', 'Any object the camera can recognise (person, car, truck, and more). Best for a first watch.', W.rule.classesMode === 'any') +
      classChoice('person', 'People', 'Only people trigger this watch.', W.rule.classesMode === 'person') +
      classChoice('vehicles', 'Vehicles', 'Cars, trucks, buses and motorcycles.', W.rule.classesMode === 'vehicles') +
      classChoice('custom', 'Choose objects', 'Pick exactly which object types count.', W.rule.classesMode === 'custom');
    var customChips = classes.map(function (name) {
      var checked = W.rule.customClasses.indexOf(name) !== -1;
      return '<label class="wiz-chip"><input type="checkbox" data-wiz-class="' + esc(name) + '"' + (checked ? ' checked' : '') + '> ' + esc(name) + '</label>';
    }).join('');
    var triggers = [
      ['appears', 'When something appears', 'Alert as soon as a matching object is seen in the area.', ''],
      ['stays', 'When something stays too long', 'Alert when a matching object stays in the area for a while.', '<label class="wiz-inline-input">Stay for <input type="number" id="wiz-dwell-seconds" min="1" max="3600" value="' + esc(W.rule.dwellSeconds) + '"> seconds</label>'],
      ['parked', 'When a vehicle stays parked', 'Alert when a vehicle stays in the same spot without moving.', '<label class="wiz-inline-input">Parked for <input type="number" id="wiz-parked-seconds" min="5" max="86400" value="' + esc(W.rule.parkedSeconds) + '"> seconds</label>'],
      ['crowd', 'When too many gather', 'Alert when the number of matching objects in the area reaches a limit.', '<label class="wiz-inline-input">More than <input type="number" id="wiz-max-count" min="2" max="100" value="' + esc(W.rule.maxCount) + '"> objects</label>'],
      ['wrongway', 'When moving the wrong way', 'Uses the allowed-direction arrow drawn on the area.', zone && zone.direction ? '<span class="wiz-ok-note">Direction arrow set.</span>' : '<span class="wiz-warn-note">No direction arrow yet. Go Back to Draw work area and use “Allowed direction”.</span>']
    ].map(function (item) {
      var checked = W.rule.trigger === item[0];
      return '<label class="wiz-choice-card' + (checked ? ' selected' : '') + '">' +
        '<input type="radio" name="wiz-trigger" value="' + item[0] + '"' + (checked ? ' checked' : '') + '>' +
        '<span class="wiz-choice-body"><strong>' + esc(item[1]) + '</strong><small>' + esc(item[2]) + '</small>' + item[3] + '</span></label>';
    }).join('');
    var sens = [
      ['quick', 'Quick', 'Very sensitive. Alerts almost immediately; best for testing and quiet areas.'],
      ['balanced', 'Balanced', 'Recommended. A short moment of calm before alerting to avoid flicker.'],
      ['strict', 'Strict', 'Less sensitive. Needs longer, clearer activity before alerting.']
    ].map(function (item) {
      var checked = W.rule.sensitivity === item[0];
      return '<label class="wiz-choice-card small' + (checked ? ' selected' : '') + '">' +
        '<input type="radio" name="wiz-sensitivity" value="' + item[0] + '"' + (checked ? ' checked' : '') + '>' +
        '<span class="wiz-choice-body"><strong>' + item[1] + '</strong><small>' + esc(item[2]) + '</small></span></label>';
    }).join('');

    body.innerHTML =
      '<div class="wiz-card">' +
      '  <div class="wiz-card-head"><h2>What should trigger an alert?</h2><p class="muted">For area <strong>' + esc(zone ? zone.name : 'your area') + '</strong>. You can change this later in the advanced editor.</p></div>' +
      '  <div class="wiz-subhead">Detect</div>' +
      '  <div class="wiz-choice-grid">' + classCards + '</div>' +
      '  <div class="wiz-chip-row' + (W.rule.classesMode === 'custom' ? '' : ' hidden') + '" id="wiz-custom-classes">' + customChips + '</div>' +
      '  <div class="wiz-subhead">Event type</div>' +
      '  <div class="wiz-choice-grid two">' + triggers + '</div>' +
      '  <div class="wiz-subhead">Sensitivity</div>' +
      '  <div class="wiz-choice-grid three">' + sens + '</div>' +
      '  <label class="wiz-toggle"><input type="checkbox" id="wiz-reclip"' + (W.rule.reclip ? ' checked' : '') + '> ' +
      '    <span><strong>Keep alerting while it is still there</strong><small>A fresh ' + esc(W.output.clipSeconds) + '-second clip and on-screen popup every ' + esc(W.output.clipSeconds) + ' seconds while the object stays in the area.</small></span></label>' +
      '</div>';

    body.querySelectorAll('input[name="wiz-classes"]').forEach(function (input) {
      input.addEventListener('change', function () {
        W.rule.classesMode = input.value;
        $('wiz-custom-classes').classList.toggle('hidden', W.rule.classesMode !== 'custom');
        body.querySelectorAll('.wiz-choice-card').forEach(function (card) {
          var radio = card.querySelector('input[name="wiz-classes"]');
          if (radio) { card.classList.toggle('selected', radio.checked); }
        });
      });
    });
    body.querySelectorAll('[data-wiz-class]').forEach(function (input) {
      input.addEventListener('change', function () {
        var name = input.dataset.wizClass;
        W.rule.customClasses = W.rule.customClasses.filter(function (n) { return n !== name; });
        if (input.checked) { W.rule.customClasses.push(name); }
      });
    });
    body.querySelectorAll('input[name="wiz-trigger"]').forEach(function (input) {
      input.addEventListener('change', function () {
        W.rule.trigger = input.value;
        body.querySelectorAll('input[name="wiz-trigger"]').forEach(function (radio) {
          var card = radio.closest('.wiz-choice-card');
          if (card) { card.classList.toggle('selected', radio.checked); }
        });
      });
    });
    body.querySelectorAll('input[name="wiz-sensitivity"]').forEach(function (input) {
      input.addEventListener('change', function () {
        W.rule.sensitivity = input.value;
        body.querySelectorAll('input[name="wiz-sensitivity"]').forEach(function (radio) {
          var card = radio.closest('.wiz-choice-card');
          if (card) { card.classList.toggle('selected', radio.checked); }
        });
      });
    });
    var dwell = $('wiz-dwell-seconds');
    if (dwell) { dwell.addEventListener('input', function () { W.rule.dwellSeconds = Number(this.value) || 10; }); }
    var parked = $('wiz-parked-seconds');
    if (parked) { parked.addEventListener('input', function () { W.rule.parkedSeconds = Number(this.value) || 60; }); }
    var maxCount = $('wiz-max-count');
    if (maxCount) { maxCount.addEventListener('input', function () { W.rule.maxCount = Number(this.value) || 3; }); }
    var reclip = $('wiz-reclip');
    if (reclip) { reclip.addEventListener('change', function () { W.rule.reclip = reclip.checked; }); }
  }

  function classChoice(value, title, text, checked) {
    return '<label class="wiz-choice-card' + (checked ? ' selected' : '') + '">' +
      '<input type="radio" name="wiz-classes" value="' + value + '"' + (checked ? ' checked' : '') + '>' +
      '<span class="wiz-choice-body"><strong>' + esc(title) + '</strong><small>' + esc(text) + '</small></span></label>';
  }

  // -------------------------------------------------------------------------
  // Step 4: when to watch (wrong time)
  // -------------------------------------------------------------------------
  function renderTimeStep(body) {
    var timezone = (W.doc.site && W.doc.site.timezone) || 'UTC';
    var mode = W.time.mode;
    var daysHtml = DAY_LABELS.map(function (label, index) {
      return '<button type="button" class="wiz-day' + (W.time.days[index] ? ' active' : '') + '" data-wiz-day="' + index + '">' + label + '</button>';
    }).join('');
    body.innerHTML =
      '<div class="wiz-card">' +
      '  <div class="wiz-card-head"><h2>When should this watch run?</h2><p class="muted">This is your <strong>wrong time</strong>. Pick the hours that matter — nothing technical to remember.</p></div>' +
      '  <div class="wiz-choice-grid two">' +
      '    <label class="wiz-choice-card' + (mode === 'always' ? ' selected' : '') + '"><input type="radio" name="wiz-time-mode" value="always"' + (mode === 'always' ? ' checked' : '') + '><span class="wiz-choice-body"><strong>All the time (24/7)</strong><small>Alert whenever the rule matches.</small></span></label>' +
      '    <label class="wiz-choice-card' + (mode === 'night' ? ' selected' : '') + '"><input type="radio" name="wiz-time-mode" value="night"' + (mode === 'night' ? ' checked' : '') + '><span class="wiz-choice-body"><strong>At night</strong><small>Every day 10:00 PM to 5:30 AM — ideal for after-hours watches.</small></span></label>' +
      '    <label class="wiz-choice-card' + (mode === 'outside' ? ' selected' : '') + '"><input type="radio" name="wiz-time-mode" value="outside"' + (mode === 'outside' ? ' checked' : '') + '><span class="wiz-choice-body"><strong>Outside working hours</strong><small>Evening and night hours, for example 6:00 PM to 6:00 AM.</small></span></label>' +
      '    <label class="wiz-choice-card' + (mode === 'custom' ? ' selected' : '') + '"><input type="radio" name="wiz-time-mode" value="custom"' + (mode === 'custom' ? ' checked' : '') + '><span class="wiz-choice-body"><strong>Custom days &amp; hours</strong><small>Choose the exact days and times.</small></span></label>' +
      '  </div>' +
      '  <div class="wiz-time-panel' + (mode === 'always' ? ' hidden' : '') + '" id="wiz-time-panel">' +
      '    <div class="wiz-day-row' + (mode === 'custom' ? '' : ' hidden') + '" id="wiz-day-row">' + daysHtml + '</div>' +
      '    <div class="wiz-time-row">' +
      '      <label>Alerts start <input type="time" id="wiz-time-start" value="' + esc(W.time.start) + '"></label>' +
      '      <label>Alerts end <input type="time" id="wiz-time-end" value="' + esc(W.time.end) + '"></label>' +
      '      <span class="muted small">Crossing midnight is supported (for example 10:00 PM to 5:30 AM).</span>' +
      '    </div>' +
      '  </div>' +
      '  <div class="wiz-time-summary" id="wiz-time-summary"></div>' +
      '  <p class="muted small">Site time zone: <strong>' + esc(timezone) + '</strong>. Change it in Admin → Guided setup / Raw config if needed.</p>' +
      '</div>';
    updateTimeSummary();
    body.querySelectorAll('input[name="wiz-time-mode"]').forEach(function (input) {
      input.addEventListener('change', function () {
        W.time.mode = input.value;
        if (W.time.mode === 'night') { W.time.start = '22:00'; W.time.end = '05:30'; W.time.days = [true, true, true, true, true, true, true]; }
        else if (W.time.mode === 'outside') { W.time.start = '18:00'; W.time.end = '06:00'; W.time.days = [true, true, true, true, true, true, true]; }
        else if (W.time.mode === 'custom' && W.time.start === '05:30' && W.time.end === '22:00') { W.time.start = '22:00'; W.time.end = '05:30'; }
        renderTimeStep(body);
      });
    });
    body.querySelectorAll('[data-wiz-day]').forEach(function (button) {
      button.addEventListener('click', function () {
        var index = Number(button.dataset.wizDay);
        W.time.days[index] = !W.time.days[index];
        button.classList.toggle('active', W.time.days[index]);
        updateTimeSummary();
      });
    });
    var start = $('wiz-time-start');
    var end = $('wiz-time-end');
    if (start) { start.addEventListener('input', function () { W.time.start = this.value; updateTimeSummary(); }); }
    if (end) { end.addEventListener('input', function () { W.time.end = this.value; updateTimeSummary(); }); }
  }

  function updateTimeSummary() {
    var box = $('wiz-time-summary');
    if (!box) { return; }
    if (W.time.mode === 'always') { box.textContent = 'This watch runs all the time, 24 hours a day.'; return; }
    var days = W.time.mode === 'custom'
      ? DAY_LABELS.filter(function (_, index) { return W.time.days[index]; }).join(', ')
      : 'every day';
    var suffix = W.time.mode === 'night' ? ' (night hours)' : (W.time.mode === 'outside' ? ' (outside working hours)' : '');
    box.textContent = 'This watch runs ' + (days || 'on no days yet') + ' from ' + W.time.start + ' to ' + W.time.end + suffix + '.';
  }

  function parseHhMm(text) {
    var match = /^([01][0-9]|2[0-3]):([0-5][0-9])$/.exec(String(text || ''));
    if (!match) { return null; }
    return Number(match[1]) * 60 + Number(match[2]);
  }

  // -------------------------------------------------------------------------
  // Step 5: clip, alerts, summary & apply
  // -------------------------------------------------------------------------
  function buildRuleName() {
    var zoneName = (activeZone() && activeZone().name) || 'Area';
    var what = W.rule.classesMode === 'any' ? 'Anything' : (W.rule.classesMode === 'person' ? 'Person' : (W.rule.classesMode === 'vehicles' ? 'Vehicle' : 'Object'));
    if (W.rule.classesMode === 'vehicles') { what = 'Vehicle'; }
    if (W.rule.trigger === 'stays') { return what + ' staying in ' + zoneName; }
    if (W.rule.trigger === 'parked') { return what + ' parked in ' + zoneName; }
    if (W.rule.trigger === 'crowd') { return 'Too many near ' + zoneName; }
    if (W.rule.trigger === 'wrongway') { return what + ' moving the wrong way in ' + zoneName; }
    return what + ' near ' + zoneName;
  }

  function buildClasses() {
    if (W.rule.classesMode === 'any') { return ['*']; }
    if (W.rule.classesMode === 'person') { return ['person']; }
    if (W.rule.classesMode === 'vehicles') { return vehicleClasses(); }
    return W.rule.customClasses.slice();
  }

  function renderReviewStep(body) {
    var channels = Object.keys(W.doc.alert_channels || {});
    var channelBox = channels.length === 0
      ? '<p class="muted small">No phone or Telegram channels yet. Popup on screen and the clip in this app work right away; channels can be added later in Alert Channels.</p>'
      : '<div class="wiz-chip-row">' + channels.map(function (id) {
          var checked = W.output.channels.indexOf(id) !== -1;
          return '<label class="wiz-chip"><input type="checkbox" data-wiz-channel="' + esc(id) + '"' + (checked ? ' checked' : '') + '> ' + esc(id) + '</label>';
        }).join('') + '</div>';
    var zone = activeZone();
    var timeSummary = W.time.mode === 'always' ? 'All the time (24/7)'
      : (W.time.mode === 'night' ? 'Every night ' + W.time.start + ' to ' + W.time.end
        : (W.time.mode === 'outside' ? 'Outside working hours ' + W.time.start + ' to ' + W.time.end
          : DAY_LABELS.filter(function (_, i) { return W.time.days[i]; }).join(', ') + ' ' + W.time.start + ' to ' + W.time.end));
    var clip = Number(W.output.clipSeconds) || 10;
    var whatText = W.rule.classesMode === 'any' ? 'Anything that moves' : (W.rule.classesMode === 'person' ? 'People' : (W.rule.classesMode === 'vehicles' ? 'Vehicles' : W.rule.customClasses.join(', ')));
    var triggerText = { appears: 'When something appears', stays: 'When it stays for ' + W.rule.dwellSeconds + ' seconds', parked: 'When a vehicle stays parked for ' + W.rule.parkedSeconds + ' seconds', crowd: 'When more than ' + W.rule.maxCount + ' objects gather', wrongway: 'When moving the wrong way' }[W.rule.trigger] || 'When something appears';
    var pre = Math.min(5, clip / 2);
    var post = clip - pre;
    body.innerHTML =
      '<div class="wiz-review-layout">' +
      '  <div class="wiz-card">' +
      '    <div class="wiz-card-head"><h2>Clip, popup & alerts</h2><p class="muted">Every detection saves a snapshot and a short clip, and pops a small card on screen without stopping the camera picture.</p></div>' +
      '    <div class="wiz-form-grid">' +
      '      <label>Clip length <select id="wiz-clip-seconds"><option value="5"' + (clip === 5 ? ' selected' : '') + '>5 seconds</option><option value="10"' + (clip === 10 ? ' selected' : '') + '>10 seconds (recommended)</option><option value="15"' + (clip === 15 ? ' selected' : '') + '>15 seconds</option><option value="20"' + (clip === 20 ? ' selected' : '') + '>20 seconds</option></select></label>' +
      '      <div class="span-all wiz-inline-note" id="wiz-clip-note">Saves ' + esc(pre) + ' s before and ' + esc(post) + ' s after each detection.</div>' +
      '    </div>' +
      '    <div class="wiz-subhead">On screen</div>' +
      '    <label class="wiz-toggle"><input type="checkbox" checked disabled><span><strong>Show a small alert popup in the app</strong><small>Shows the snapshot right away, plays the clip when ready, and keeps the live camera view running.</small></span></label>' +
      '    <label class="wiz-toggle"><input type="checkbox" id="wiz-sound"' + (W.output.sound ? ' checked' : '') + '><span><strong>Play a soft sound for new alerts</strong><small>You can also mute/unmute from the Live Overview header.</small></span></label>' +
      '    <div class="wiz-subhead">Send alerts elsewhere (optional)</div>' +
      channelBox +
      '  </div>' +
      '  <div class="wiz-card wiz-summary-card">' +
      '    <div class="wiz-card-head"><h2>Review</h2><p class="muted">Everything will be applied together when you click Start watching.</p></div>' +
      '    <dl class="wiz-summary-list">' +
      '      <dt>Camera</dt><dd>' + esc(W.camera.name || W.camera.id || 'Camera') + '</dd>' +
      '      <dt>Area</dt><dd>' + esc(zone ? zone.name : '—') + '</dd>' +
      '      <dt>What</dt><dd>' + esc(whatText) + '</dd>' +
      '      <dt>Moment</dt><dd>' + esc(triggerText) + '</dd>' +
      '      <dt>When</dt><dd>' + esc(timeSummary) + ' (' + esc((W.doc.site && W.doc.site.timezone) || 'UTC') + ')</dd>' +
      '      <dt>Clip</dt><dd>' + esc(clip) + ' seconds · snapshot included</dd>' +
      '      <dt>While still there</dt><dd>' + (W.rule.reclip ? 'Fresh clip + popup every ' + esc(clip) + ' seconds' : 'One clip until it leaves') + '</dd>' +
      '      <dt>Channels</dt><dd>' + esc(W.output.channels.length ? W.output.channels.join(', ') : 'On-screen popup only') + '</dd>' +
      '    </dl>' +
      '    <p class="muted small">You can edit every detail later in Zones, Masks &amp; Rules.</p>' +
      '  </div>' +
      '</div>';

    $('wiz-clip-seconds').addEventListener('change', function () {
      W.output.clipSeconds = Number(this.value) || 10;
      renderReviewStep(body);
    });
    $('wiz-sound').addEventListener('change', function () { W.output.sound = this.checked; });
    body.querySelectorAll('[data-wiz-channel]').forEach(function (input) {
      input.addEventListener('change', function () {
        var id = input.dataset.wizChannel;
        W.output.channels = W.output.channels.filter(function (c) { return c !== id; });
        if (input.checked) { W.output.channels.push(id); }
      });
    });
  }

  function buildFinalDocument() {
    var doc = W.doc;
    var cam = currentCameraDoc();
    if (!cam) { throw new Error('No camera selected.'); }
    var zone = activeZone();
    if (!zone || !Array.isArray(zone.polygon) || zone.polygon.length < 3) {
      throw new Error('Draw a work area before starting.');
    }
    // Make sure camera data is up to date.
    cam.name = W.camera.name.trim() || cam.name || cam.id;
    cam.enabled = true;
    cam.zones = clone(W.zones);
    if (!Array.isArray(cam.rules)) { cam.rules = []; }
    var validZoneIds = {};
    cam.zones.forEach(function (z) { validZoneIds[z.id] = true; });
    cam.rules = cam.rules.filter(function (existingRule) {
      if (!existingRule || typeof existingRule !== 'object') { return false; }
      if (existingRule.type === 'line_crossing') { return true; }
      var refs = Array.isArray(existingRule.zones) ? existingRule.zones
        : (existingRule.zone ? [existingRule.zone] : []);
      return refs.every(function (id) { return validZoneIds[id] === true; });
    });

    var classes = buildClasses();
    if (classes.length === 0) { throw new Error('Choose at least one object type.'); }
    var sensitivity = {
      quick: { min_hits: 1, window_seconds: 2.0, release_seconds: 1.0, cooldown: 5, min_confidence: 0.25 },
      balanced: { min_hits: 2, window_seconds: 2.0, release_seconds: 1.5, cooldown: 10, min_confidence: 0.35 },
      strict: { min_hits: 3, window_seconds: 3.0, release_seconds: 2.0, cooldown: 20, min_confidence: 0.45 }
    }[W.rule.sensitivity] || { min_hits: 2, window_seconds: 2.0, release_seconds: 1.5, cooldown: 10, min_confidence: 0.35 };

    var type = 'zone_presence';
    var params = { min_confidence: sensitivity.min_confidence };
    if (W.rule.trigger === 'appears') {
      type = 'zone_presence'; params.min_dwell_seconds = 0;
    } else if (W.rule.trigger === 'stays') {
      type = 'zone_presence'; params.min_dwell_seconds = Math.max(1, Number(W.rule.dwellSeconds) || 10);
    } else if (W.rule.trigger === 'parked') {
      type = 'stationary';
      params.min_dwell_seconds = Math.max(5, Number(W.rule.parkedSeconds) || 60);
      params.max_speed_norm = 0.008;
      params.min_track_age_seconds = 1.0;
      params.min_speed_samples = 3;
    } else if (W.rule.trigger === 'crowd') {
      type = 'crowding';
      params.max_count = Math.max(2, Number(W.rule.maxCount) || 3);
      params.min_dwell_seconds = 5;
    } else if (W.rule.trigger === 'wrongway') {
      type = 'wrong_direction';
      params.tolerance_deg = 30;
      params.min_speed_norm = 0.015;
      params.min_track_age_seconds = 1.0;
      if (!zone.direction) { throw new Error('Draw the allowed direction arrow in the area step first.'); }
    }

    var ruleIds = cam.rules.map(function (r) { return r.id; });
    var ruleId = uniqueId(ruleIds, 'watch_' + slugify((zone.id || zone.name || 'area')));
    var scheduleId = 'always';
    if (W.time.mode !== 'always') {
      var scheduleIds = (doc.schedules || []).map(function (s) { return s.id; });
      scheduleId = uniqueId(scheduleIds, 'watch_hours');
      var days = W.time.mode === 'custom'
        ? DAY_KEYS.filter(function (_, i) { return W.time.days[i]; })
        : DAY_KEYS.slice();
      if (days.length === 0) { throw new Error('Choose at least one day for the schedule.'); }
      doc.schedules.push({
        id: scheduleId,
        timezone: (doc.site && doc.site.timezone) || 'UTC',
        days: days,
        windows: [{ start: W.time.start, end: W.time.end }]
      });
    }

    var clip = Number(W.output.clipSeconds) || 10;
    var rule = {
      id: ruleId,
      name: buildRuleName(),
      type: type,
      enabled: true,
      severity: 'high',
      zones: [zone.id],
      target_classes: classes,
      schedule: scheduleId,
      params: params,
      persistence: {
        min_hits: sensitivity.min_hits,
        window_seconds: sensitivity.window_seconds,
        release_seconds: sensitivity.release_seconds
      },
      cooldown: { seconds: sensitivity.cooldown, scope: 'zone' },
      notify: W.output.channels.slice(),
      use_baseline: false,
      min_score: 0.6,
      max_event_seconds: W.rule.reclip ? clip : 0
    };
    cam.rules.push(rule);

    // Clip timing and UI preferences.
    var pre = Math.min(5, clip / 2);
    var post = clip - pre;
    doc.runtime.evidence.pre_seconds = pre;
    doc.runtime.evidence.post_seconds = post;
    doc.runtime.evidence.max_clip_seconds = clip;
    doc.runtime.guard_ui.sound_enabled_default = !!W.output.sound;
    doc.runtime.guard_ui.autoplay_clip = true;
    doc.runtime.guard_ui.clip_preview_seconds = clip;
    return doc;
  }

  async function applyWizard() {
    if (W.busy) { return; }
    setError('');
    var document;
    try {
      document = buildFinalDocument();
    } catch (err) {
      setError(err.message || 'Please review your setup.');
      return;
    }
    W.busy = true;
    renderShell();
    try {
      await SS.api('POST', '/api/config/apply?note=' + encodeURIComponent('Guided setup'), document);
      W.busy = false;
      W.success = true;
      try { await SS.ensureConfigLoaded(true); } catch (err) { /* ignore */ }
      renderShell();
    } catch (err) {
      W.busy = false;
      var message = err.message || 'Could not apply configuration.';
      if (err.data && err.data.errors && err.data.errors.length > 0) {
        message = err.data.errors.slice(0, 3).map(function (e) {
          return (e.path ? e.path + ': ' : '') + e.message;
        }).join('\n');
      }
      setError(message);
      renderShell();
    }
  }

  function renderSuccess(body) {
    var zone = activeZone();
    body.innerHTML =
      '<div class="wiz-card wiz-success">' +
      '  <div class="wiz-success-icon">✓</div>' +
      '  <h2>You are watching</h2>' +
      '  <p class="muted">Saved and applied. The camera is running and alerts will pop up on screen with a snapshot and clip.</p>' +
      '  <div class="wiz-success-summary">' +
      '    <div><strong>' + esc(W.camera.name || 'Camera') + '</strong><span>' + esc(zone ? zone.name : 'Area') + '</span></div>' +
      '    <div><strong>' + esc(W.rule.classesMode === 'any' ? 'Anything that moves' : (W.rule.classesMode === 'person' ? 'People' : 'Selected objects')) + '</strong><span>' + esc(buildRuleName()) + '</span></div>' +
      '  </div>' +
      '  <div class="wiz-success-actions">' +
      '    <a class="btn primary" href="/live">Open Live Overview</a>' +
      '    <button type="button" class="btn" id="wiz-add-another">Add another watch</button>' +
      '    <a class="btn ghost" href="#dashboard" data-wiz-skip>Go to Admin dashboard</a>' +
      '  </div>' +
      '</div>';
    var skip = body.querySelector('[data-wiz-skip]');
    if (skip) { skip.addEventListener('click', function (event) { event.preventDefault(); SS.navigate('dashboard'); }); }
    var another = $('wiz-add-another');
    if (another) {
      another.addEventListener('click', function () {
        render(W.container).catch(function (err) { SS.toast(err.message || 'Could not reload', true); });
      });
    }
    var footer = document.querySelector('.wiz-footer');
    if (footer) { footer.classList.add('hidden'); }
  }

  window.SSWizard = {
    render: render
  };
})();
