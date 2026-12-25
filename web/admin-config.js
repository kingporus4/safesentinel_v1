/* Safe Sentinel admin console — configuration editors (zones, masks, rules,
   cameras, schedules, alert channels, raw JSON). Loaded before admin.js. */
(function () {
  'use strict';

  var SS = window.SS;
  var DAYS = [['mon', 'Mon'], ['tue', 'Tue'], ['wed', 'Wed'], ['thu', 'Thu'], ['fri', 'Fri'], ['sat', 'Sat'], ['sun', 'Sun']];
  var RULE_TYPES = ['zone_presence', 'loitering', 'stationary', 'wrong_direction', 'proximity', 'crowding', 'line_crossing', 'baseline_anomaly'];
  var ZONE_COLORS = ['#3da5ff', '#37c978', '#f0b429', '#f2555a', '#b18cff', '#2fd0c9', '#ff8f4d', '#7bd389'];

  function $id(id) { return document.getElementById(id); }

  function esc(value) { return SS.esc(value); }

  function round3(value) {
    return Math.round(Math.max(0, Math.min(1, value)) * 1000) / 1000;
  }

  function slug(value) {
    return String(value || '').toLowerCase().trim().replace(/[^a-z0-9_-]+/g, '_').replace(/^_+|_+$/g, '');
  }

  function uniqueId(existing, prefix) {
    var n = 1;
    while (existing.indexOf(prefix + '_' + n) !== -1 || existing.indexOf(prefix + n) !== -1) { n += 1; }
    return prefix + '_' + n;
  }

  function cameraById(doc, id) {
    if (!doc || !Array.isArray(doc.cameras)) { return null; }
    for (var i = 0; i < doc.cameras.length; i++) {
      if (doc.cameras[i].id === id) { return doc.cameras[i]; }
    }
    return null;
  }

  function ruleParamsToInputs(params) {
    params = params || {};
    var keys = ['min_dwell_seconds', 'min_confidence', 'max_speed_norm', 'min_speed_norm',
      'min_track_age_seconds', 'min_distance_norm', 'min_count', 'max_count'];
    return keys.map(function (key) {
      var value = params[key] !== undefined && params[key] !== null ? params[key] : '';
      return '<label>' + esc(key) + '<input type="number" step="any" data-param="' + key + '" value="' + esc(value) + '" placeholder="default"></label>';
    }).join('');
  }

  // ---------------------------------------------------------------------------
  // Zones, privacy masks and rules editor (canvas)
  // ---------------------------------------------------------------------------
  async function renderZonesPage(container) {
    var shell = await SS.configShell(container);
    var body = shell.body;
    body.innerHTML = '' +
      '<div class="card">' +
      '  <div class="form-grid" style="margin-bottom:10px">' +
      '    <label>Camera <select id="ed-camera"></select></label>' +
      '    <div class="span-all editor-toolbar" id="ed-toolbar">' +
      '      <button type="button" class="btn small" id="ed-tool-select">Select / Move</button>' +
      '      <button type="button" class="btn small" id="ed-tool-zone">Add zone polygon</button>' +
      '      <button type="button" class="btn small" id="ed-tool-mask">Add privacy mask</button>' +
      '      <button type="button" class="btn small" id="ed-tool-direction">Draw direction arrow</button>' +
      '      <button type="button" class="btn small" id="ed-finish">Finish polygon</button>' +
      '      <button type="button" class="btn small" id="ed-undo">Undo</button>' +
      '      <button type="button" class="btn small" id="ed-snapshot">Load snapshot</button>' +
      '    </div>' +
      '  </div>' +
      '  <div class="editor-layout">' +
      '    <div>' +
      '      <div class="canvas-wrap"><canvas id="ed-canvas"></canvas></div>' +
      '      <p id="ed-hint" class="muted small"></p>' +
      '    </div>' +
      '    <div>' +
      '      <div class="tabs" id="ed-tabs">' +
      '        <button type="button" class="tab-btn" data-tab="zones">Zones</button>' +
      '        <button type="button" class="tab-btn" data-tab="masks">Privacy masks</button>' +
      '        <button type="button" class="tab-btn" data-tab="rules">Rules</button>' +
      '      </div>' +
      '      <div id="ed-panel"></div>' +
      '    </div>' +
      '  </div>' +
      '</div>';

    var doc = SS.state.draftDoc;
    var editor = SS.state.editor;
    editor.undo = [];
    editor.pending = null;
    editor.pendingDirection = null;
    editor.drag = null;
    editor.ruleDraft = null;
    editor.ruleIndex = -1;
    editor.tool = 'select';
    editor.snapshotFor = null;
    editor.snapshotImg = null;
    editor.snapshotFailed = false;
    editor.message = '';

    var cameraSelect = $id('ed-camera');
    if (!doc.cameras || doc.cameras.length === 0) {
      body.innerHTML = '<p class="empty">No cameras are configured yet. Add a camera under “Cameras &amp; Streams” first.</p>';
      return;
    }
    cameraSelect.innerHTML = doc.cameras.map(function (camera) {
      return '<option value="' + esc(camera.id) + '">' + esc(camera.name || camera.id) + '</option>';
    }).join('');
    if (!cameraById(doc, editor.cameraId)) { editor.cameraId = doc.cameras[0].id; }
    cameraSelect.value = editor.cameraId;

    var canvas = $id('ed-canvas');
    var ctx = canvas.getContext('2d');
    var view = { x: 0, y: 0, w: 1, h: 1 };
    var pendingDragStart = null;

    function camera() { return cameraById(SS.state.draftDoc, editor.cameraId); }
    function zones() { var c = camera(); if (!c) { return []; } if (!Array.isArray(c.zones)) { c.zones = []; } return c.zones; }
    function masks() { var c = camera(); if (!c) { return []; } if (!Array.isArray(c.privacy_masks)) { c.privacy_masks = []; } return c.privacy_masks; }
    function rules() { var c = camera(); if (!c) { return []; } if (!Array.isArray(c.rules)) { c.rules = []; } return c.rules; }
    function selectedZone() {
      if (!editor.selected || editor.selected.type !== 'zone') { return null; }
      var list = zones();
      for (var i = 0; i < list.length; i++) { if (list[i].id === editor.selected.id) { return list[i]; } }
      return null;
    }
    function selectedMask() {
      if (!editor.selected || editor.selected.type !== 'mask') { return null; }
      var list = masks();
      for (var i = 0; i < list.length; i++) { if (list[i].id === editor.selected.id) { return list[i]; } }
      return null;
    }
  function pushUndo() {
    editor.undo.push(SS.clone(SS.state.draftDoc));
    if (editor.undo.length > 25) { editor.undo.shift(); }
    if (SS && typeof SS.pushConfigUndo === 'function') { SS.pushConfigUndo(); }
  }

    function setAspect() {
      var aspect = 16 / 9;
      if (editor.snapshotImg && editor.snapshotImg.naturalWidth > 0) {
        aspect = editor.snapshotImg.naturalWidth / editor.snapshotImg.naturalHeight;
      } else if (camera() && camera().stream) {
        var w = Number(camera().stream.analysis_width) || 16;
        var h = Number(camera().stream.analysis_height) || 9;
        aspect = w / h;
      }
      editor.aspect = aspect;
      canvas.width = 960;
      canvas.height = Math.round(Math.max(320, Math.min(720, 960 / aspect)));
      if (canvas.width / canvas.height > aspect) {
        view.h = canvas.height;
        view.w = canvas.height * aspect;
        view.x = (canvas.width - view.w) / 2;
        view.y = 0;
      } else {
        view.w = canvas.width;
        view.h = canvas.width / aspect;
        view.x = 0;
        view.y = (canvas.height - view.h) / 2;
      }
    }

    function toPixel(point) {
      return { x: view.x + point[0] * view.w, y: view.y + point[1] * view.h };
    }
    function eventPoint(event) {
      var rect = canvas.getBoundingClientRect();
      if (rect.width <= 0 || rect.height <= 0) { return { x: 0, y: 0 }; }
      var px = (event.clientX - rect.left) * (canvas.width / rect.width);
      var py = (event.clientY - rect.top) * (canvas.height / rect.height);
      return { x: px, y: py };
    }
    function toNormalized(event) {
      var p = eventPoint(event);
      return [round3((p.x - view.x) / view.w), round3((p.y - view.y) / view.h)];
    }

    function drawPolygon(points, stroke, fill, dashed) {
      if (!points || points.length === 0) { return; }
      ctx.save();
      ctx.beginPath();
      points.forEach(function (point, index) {
        var p = toPixel(point);
        if (index === 0) { ctx.moveTo(p.x, p.y); } else { ctx.lineTo(p.x, p.y); }
      });
      if (points.length >= 3) { ctx.closePath(); }
      if (fill) { ctx.fillStyle = fill; ctx.fill(); }
      if (stroke) {
        ctx.strokeStyle = stroke;
        ctx.lineWidth = 2;
        ctx.setLineDash(dashed ? [7, 5] : []);
        ctx.stroke();
      }
      ctx.restore();
    }

    function drawHandles(points, color) {
      points.forEach(function (point) {
        var p = toPixel(point);
        ctx.beginPath();
        ctx.arc(p.x, p.y, 6, 0, Math.PI * 2);
        ctx.fillStyle = '#0f1419';
        ctx.fill();
        ctx.lineWidth = 2;
        ctx.strokeStyle = color;
        ctx.stroke();
      });
    }

    function draw() {
      ctx.clearRect(0, 0, canvas.width, canvas.height);
      ctx.fillStyle = '#0a0e13';
      ctx.fillRect(0, 0, canvas.width, canvas.height);
      if (editor.snapshotImg) {
        ctx.drawImage(editor.snapshotImg, view.x, view.y, view.w, view.h);
      } else {
        ctx.fillStyle = '#101a24';
        ctx.fillRect(view.x, view.y, view.w, view.h);
        ctx.strokeStyle = '#22303f';
        ctx.lineWidth = 1;
        for (var gx = 1; gx < 8; gx++) {
          var x = view.x + (view.w * gx) / 8;
          ctx.beginPath(); ctx.moveTo(x, view.y); ctx.lineTo(x, view.y + view.h); ctx.stroke();
        }
        for (var gy = 1; gy < 6; gy++) {
          var y = view.y + (view.h * gy) / 6;
          ctx.beginPath(); ctx.moveTo(view.x, y); ctx.lineTo(view.x + view.w, y); ctx.stroke();
        }
        ctx.fillStyle = '#6b7b8f';
        ctx.font = '16px sans-serif';
        ctx.fillText('No snapshot loaded — polygons use the camera frame aspect ratio', view.x + 16, view.y + 28);
      }

      masks().forEach(function (mask) {
        var selected = editor.selected && editor.selected.type === 'mask' && editor.selected.id === mask.id;
        drawPolygon(mask.polygon, selected ? '#ffb38a' : '#f2555a', 'rgba(242, 85, 90, 0.22)', !selected);
        if (selected) { drawHandles(mask.polygon, '#ffb38a'); }
      });
      zones().forEach(function (zone) {
        var selected = editor.selected && editor.selected.type === 'zone' && editor.selected.id === zone.id;
        var color = zone.color || '#3da5ff';
        drawPolygon(zone.polygon, selected ? '#ffffff' : color, 'rgba(61, 165, 255, 0.14)', false);
        if (zone.polygon && zone.polygon.length > 0) {
          var center = zone.polygon.reduce(function (acc, p) { return [acc[0] + p[0] / zone.polygon.length, acc[1] + p[1] / zone.polygon.length]; }, [0, 0]);
          var cp = toPixel(center);
          ctx.fillStyle = '#ffffff';
          ctx.font = 'bold 14px sans-serif';
          ctx.fillText(zone.name || zone.id, cp.x + 6, cp.y - 6);
        }
        if (selected) { drawHandles(zone.polygon, color); }
        if (zone.direction && zone.direction.from && zone.direction.to) {
          var from = toPixel(zone.direction.from);
          var to = toPixel(zone.direction.to);
          ctx.save();
          ctx.strokeStyle = '#f0b429';
          ctx.fillStyle = '#f0b429';
          ctx.lineWidth = 3;
          ctx.beginPath(); ctx.moveTo(from.x, from.y); ctx.lineTo(to.x, to.y); ctx.stroke();
          var angle = Math.atan2(to.y - from.y, to.x - from.x);
          ctx.beginPath();
          ctx.moveTo(to.x, to.y);
          ctx.lineTo(to.x - 14 * Math.cos(angle - 0.4), to.y - 14 * Math.sin(angle - 0.4));
          ctx.lineTo(to.x - 14 * Math.cos(angle + 0.4), to.y - 14 * Math.sin(angle + 0.4));
          ctx.closePath();
          ctx.fill();
          ctx.restore();
        }
      });
      if (editor.pending && editor.pending.length > 0) {
        drawPolygon(editor.pending, '#37c978', 'rgba(55, 201, 120, 0.18)', true);
        drawHandles(editor.pending, '#37c978');
      }
      if (editor.pendingDirection && editor.pendingDirection.length === 1) {
        drawHandles(editor.pendingDirection, '#f0b429');
      }
    }

    function hint(text) {
      editor.message = text || '';
      $id('ed-hint').textContent = editor.message || 'Select, drag or add geometry. Changes go into the draft until you apply them.';
    }

    function updateToolbar() {
      ['select', 'zone', 'mask', 'direction'].forEach(function (name) {
        var button = $id('ed-tool-' + name);
        if (button) { button.classList.toggle('active', editor.tool === name); }
      });
      var panel = $id('ed-panel');
      if (panel && editor.tool === 'select' && camera()) {
        // keep panel rendering owned by renderPanel()
      }
    }

    function renderPanel() {
      var panel = $id('ed-panel');
      var tabs = $id('ed-tabs').querySelectorAll('.tab-btn');
      for (var i = 0; i < tabs.length; i++) { tabs[i].classList.toggle('active', tabs[i].dataset.tab === editor.tab); }
      if (editor.tab === 'zones') { renderZonesPanel(panel); }
      else if (editor.tab === 'masks') { renderMasksPanel(panel); }
      else { renderRulesPanel(panel); }
    }

    function renderZonesPanel(panel) {
      var list = zones();
      var html = '<div class="section-title"><h3>Zones</h3><button type="button" class="btn small" id="ed-add-zone">Add zone</button></div>';
      html += '<div class="list" id="ed-zone-list">';
      if (list.length === 0) { html += '<p class="empty">No zones yet. Use “Add zone” and click corners on the image.</p>'; }
      list.forEach(function (zone) {
        var selected = editor.selected && editor.selected.type === 'zone' && editor.selected.id === zone.id;
        html += '<div class="list-item' + (selected ? ' selected' : '') + '" data-zone="' + esc(zone.id) + '">' +
          '<span><span class="legend-swatch" style="background:' + esc(zone.color || '#3da5ff') + '"></span>' + esc(zone.name || zone.id) + '</span>' +
          '<span class="muted small">' + esc(zone.id) + '</span></div>';
      });
      html += '</div>';
      var zone = selectedZone();
      if (zone) {
        html += '<div class="section-title"><h3>Zone details</h3><button type="button" class="btn small danger" id="ed-delete-zone">Delete zone</button></div>' +
          '<div class="form-grid">' +
          '<label>Name <input id="ed-zone-name" value="' + esc(zone.name || '') + '"></label>' +
          '<label>Color <input id="ed-zone-color" type="color" value="' + esc(zone.color || '#3da5ff') + '"></label>' +
          '<label>Severity hint <select id="ed-zone-severity">' +
          ['low', 'medium', 'high', 'critical'].map(function (s) { return '<option value="' + s + '"' + ((zone.severity_hint || 'high') === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') +
          '</select></label>' +
          '<label>Direction tolerance (deg) <input id="ed-zone-tolerance" type="number" min="0" max="180" step="1" value="' + esc(zone.direction && zone.direction.tolerance_deg !== undefined ? zone.direction.tolerance_deg : 30) + '"></label>' +
          '<div class="span-all btn-row">' +
          '<button type="button" class="btn small" id="ed-set-direction">' + (zone.direction ? 'Redraw direction arrow' : 'Set direction arrow') + '</button>' +
          (zone.direction ? '<button type="button" class="btn small ghost" id="ed-clear-direction">Clear direction</button>' : '') +
          '</div>' +
          '</div>' +
          '<p class="muted small">' + (zone.polygon ? zone.polygon.length : 0) + ' vertices. Drag handles to reshape, right-click a vertex to remove it, or set a direction arrow for wrong-way rules.</p>';
      }
      panel.innerHTML = html;

      var addBtn = $id('ed-add-zone');
      if (addBtn) { addBtn.addEventListener('click', startAddZone); }
      var listEl = $id('ed-zone-list');
      if (listEl) {
        listEl.addEventListener('click', function (event) {
          var item = event.target.closest('[data-zone]');
          if (!item) { return; }
          editor.selected = { type: 'zone', id: item.dataset.zone };
          editor.pending = null;
          editor.pendingDirection = null;
          editor.tool = 'select';
          hint('');
          updateToolbar(); draw(); renderPanel();
        });
      }
      var deleteBtn = $id('ed-delete-zone');
      if (deleteBtn) {
        deleteBtn.addEventListener('click', async function () {
          if (!zone || !(await SS.confirmDialog('Delete zone “' + (zone.name || zone.id) + '”? Rules referencing it will need updating.', { title: 'Delete zone', okLabel: 'Delete zone', danger: true }))) { return; }
          pushUndo();
          var list = zones();
          list.splice(list.indexOf(zone), 1);
          editor.selected = null;
          SS.markDirty(); hint('Zone deleted (draft).'); draw(); renderPanel();
        });
      }
      var nameInput = $id('ed-zone-name');
      if (nameInput) { nameInput.addEventListener('change', function () { if (zone) { pushUndo(); zone.name = nameInput.value; SS.markDirty(); draw(); } }); }
      var colorInput = $id('ed-zone-color');
      if (colorInput) { colorInput.addEventListener('change', function () { if (zone) { pushUndo(); zone.color = colorInput.value; SS.markDirty(); draw(); renderPanel(); } }); }
      var severityInput = $id('ed-zone-severity');
      if (severityInput) { severityInput.addEventListener('change', function () { if (zone) { pushUndo(); zone.severity_hint = severityInput.value; SS.markDirty(); } }); }
      var toleranceInput = $id('ed-zone-tolerance');
      if (toleranceInput) {
        toleranceInput.addEventListener('change', function () {
          if (!zone) { return; }
          if (zone.direction) { pushUndo(); zone.direction.tolerance_deg = Number(toleranceInput.value) || 30; SS.markDirty(); draw(); }
        });
      }
      var setDirection = $id('ed-set-direction');
      if (setDirection) { setDirection.addEventListener('click', startDirection); }
      var clearDirection = $id('ed-clear-direction');
      if (clearDirection) {
        clearDirection.addEventListener('click', function () {
          if (!zone) { return; }
          pushUndo(); delete zone.direction; SS.markDirty(); hint('Direction cleared (draft).'); draw(); renderPanel();
        });
      }
    }

    function renderMasksPanel(panel) {
      var list = masks();
      var html = '<div class="section-title"><h3>Privacy masks</h3><button type="button" class="btn small" id="ed-add-mask">Add mask</button></div>' +
        '<p class="muted small">Masked areas are blacked out before evidence JPEGs are encoded. “Exclude analysis” also hides them from detection and motion.</p>' +
        '<div class="list" id="ed-mask-list">';
      if (list.length === 0) { html += '<p class="empty">No privacy masks yet.</p>'; }
      list.forEach(function (mask) {
        var selected = editor.selected && editor.selected.type === 'mask' && editor.selected.id === mask.id;
        html += '<div class="list-item' + (selected ? ' selected' : '') + '" data-mask="' + esc(mask.id) + '">' +
          '<span><span class="legend-swatch" style="background:#f2555a"></span>' + esc(mask.id) + '</span>' +
          '<span class="muted small">' + (mask.exclude_from_evidence ? 'evidence' : '') + (mask.exclude_from_analysis ? ' analysis' : '') + '</span></div>';
      });
      html += '</div>';
      var mask = selectedMask();
      if (mask) {
        html += '<div class="section-title"><h3>Mask details</h3><button type="button" class="btn small danger" id="ed-delete-mask">Delete mask</button></div>' +
          '<div class="form-grid">' +
          '<label>Id <input id="ed-mask-id" value="' + esc(mask.id) + '"></label>' +
          '<div class="span-all checkbox-row">' +
          '<label class="inline"><input type="checkbox" id="ed-mask-evidence"' + (mask.exclude_from_evidence ? ' checked' : '') + '> Hide from evidence</label>' +
          '<label class="inline"><input type="checkbox" id="ed-mask-analysis"' + (mask.exclude_from_analysis ? ' checked' : '') + '> Exclude from analysis</label>' +
          '</div></div>';
      }
      panel.innerHTML = html;

      var addBtn = $id('ed-add-mask');
      if (addBtn) { addBtn.addEventListener('click', startAddMask); }
      var listEl = $id('ed-mask-list');
      if (listEl) {
        listEl.addEventListener('click', function (event) {
          var item = event.target.closest('[data-mask]');
          if (!item) { return; }
          editor.selected = { type: 'mask', id: item.dataset.mask };
          editor.pending = null;
          editor.pendingDirection = null;
          editor.tool = 'select';
          hint('');
          draw(); renderPanel();
        });
      }
      var deleteBtn = $id('ed-delete-mask');
      if (deleteBtn) {
        deleteBtn.addEventListener('click', async function () {
          if (!mask || !(await SS.confirmDialog('Delete privacy mask “' + mask.id + '”?', { title: 'Delete privacy mask', okLabel: 'Delete mask', danger: true }))) { return; }
          pushUndo();
          var list2 = masks();
          list2.splice(list2.indexOf(mask), 1);
          editor.selected = null;
          SS.markDirty(); hint('Privacy mask deleted (draft).'); draw(); renderPanel();
        });
      }
      var idInput = $id('ed-mask-id');
      if (idInput) {
        idInput.addEventListener('change', function () {
          if (!mask) { return; }
          var next = slug(idInput.value);
          if (!next) { idInput.value = mask.id; return; }
          var exists = masks().some(function (other) { return other !== mask && other.id === next; });
          if (exists) { SS.toast('Another mask already uses that id', true); idInput.value = mask.id; return; }
          pushUndo(); mask.id = next; editor.selected.id = next; SS.markDirty(); draw(); renderPanel();
        });
      }
      var evidenceBox = $id('ed-mask-evidence');
      if (evidenceBox) { evidenceBox.addEventListener('change', function () { if (mask) { pushUndo(); mask.exclude_from_evidence = evidenceBox.checked; SS.markDirty(); renderPanel(); } }); }
      var analysisBox = $id('ed-mask-analysis');
      if (analysisBox) { analysisBox.addEventListener('change', function () { if (mask) { pushUndo(); mask.exclude_from_analysis = analysisBox.checked; SS.markDirty(); renderPanel(); } }); }
    }

    function modelClasses() {
      var doc = SS.state.draftDoc;
      var modelId = doc.runtime && doc.runtime.inference ? doc.runtime.inference.model_id : '';
      var entry = doc.models && modelId ? doc.models[modelId] : null;
      if (!entry || !entry.class_map) { return ['person', 'car', 'truck']; }
      var seen = {};
      var out = [];
      Object.keys(entry.class_map).forEach(function (key) {
        var name = entry.class_map[key];
        if (!seen[name]) { seen[name] = true; out.push(name); }
      });
      return out;
    }

    function renderRulesPanel(panel) {
      var list = rules();
      var cam = camera();
      var html = '<div class="section-title"><h3>Rules</h3><button type="button" class="btn small" id="ed-add-rule">Add rule</button></div>';
      html += '<div class="list" id="ed-rule-list">';
      if (list.length === 0) { html += '<p class="empty">No rules yet. Use “Add rule” to build one from a template.</p>'; }
      list.forEach(function (rule, index) {
        html += '<div class="list-item" data-rule-index="' + index + '">' +
          '<span><strong>' + esc(rule.name || rule.id) + '</strong><br><span class="muted small">' + esc(rule.type) + ' • ' + esc(rule.severity || '') + ' • ' + esc((rule.zones || []).join(', ') || 'no zone') + '</span></span>' +
          '<span class="badge ' + (rule.enabled === false ? 'bad' : 'good') + '">' + (rule.enabled === false ? 'off' : 'on') + '</span></div>';
      });
      html += '</div>';

      if (editor.ruleDraft) {
        var rule = editor.ruleDraft;
        var scheduling = (SS.state.draftDoc.schedules || []).map(function (s) { return s.id; });
        var channels = Object.keys(SS.state.draftDoc.alert_channels || {});
        var classes = modelClasses();
        var zonesList = zones();
        var params = rule.params || {};
        html += '<div class="section-title"><h3>' + (editor.ruleIndex >= 0 ? 'Edit rule' : 'New rule') + '</h3></div>' +
          '<div class="form-grid">' +
          '<label>Rule id <input id="rf-id" value="' + esc(rule.id || '') + '"></label>' +
          '<label>Name <input id="rf-name" value="' + esc(rule.name || '') + '"></label>' +
          '<label>Type <select id="rf-type">' + RULE_TYPES.map(function (t) { return '<option value="' + t + '"' + (rule.type === t ? ' selected' : '') + '>' + t + '</option>'; }).join('') + '</select></label>' +
          '<label>Severity <select id="rf-severity">' + ['low', 'medium', 'high', 'critical'].map(function (s) { return '<option value="' + s + '"' + ((rule.severity || 'high') === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') + '</select></label>' +
          '<label>Schedule <select id="rf-schedule"><option value="always"' + ((rule.schedule || 'always') === 'always' ? ' selected' : '') + '>always</option>' +
          scheduling.map(function (s) { return '<option value="' + esc(s) + '"' + (rule.schedule === s ? ' selected' : '') + '>' + esc(s) + '</option>'; }).join('') + '</select></label>' +
          '<label class="inline"><input type="checkbox" id="rf-enabled"' + (rule.enabled !== false ? ' checked' : '') + '> Enabled</label>' +
          '<div class="span-all"><span class="muted small">Zones</span><div class="checkbox-row">' +
          (zonesList.length === 0 ? '<span class="muted small">Add a zone first.</span>' : zonesList.map(function (z) {
            var checked = (rule.zones || []).indexOf(z.id) !== -1;
            return '<label class="inline"><input type="checkbox" data-rf-zone="' + esc(z.id) + '"' + (checked ? ' checked' : '') + '> ' + esc(z.name || z.id) + '</label>';
          }).join('')) + '</div></div>' +
          '<div class="span-all"><span class="muted small">Notify channels</span><div class="checkbox-row">' +
          (channels.length === 0 ? '<span class="muted small">No alert channels configured.</span>' : channels.map(function (ch) {
            var checked = (rule.notify || []).indexOf(ch) !== -1;
            return '<label class="inline"><input type="checkbox" data-rf-channel="' + esc(ch) + '"' + (checked ? ' checked' : '') + '> ' + esc(ch) + '</label>';
          }).join('')) + '</div></div>' +
          '<label class="span-all">Target classes (comma separated; use * for anything — available: ' + esc(classes.join(', ')) + ')' +
          '<input id="rf-classes" value="' + esc((rule.target_classes || []).join(', ')) + '" placeholder="* or person, car"></label>' +
          '</div>' +
          '<div class="section-title"><h3>Detection parameters</h3></div>' +
          '<div class="form-grid">' + ruleParamsToInputs(params) + '</div>' +
          '<div class="section-title"><h3>Persistence, cooldown and score</h3></div>' +
          '<div class="form-grid">' +
          '<label>min_hits <input id="rf-min-hits" type="number" min="1" step="1" value="' + esc((rule.persistence && rule.persistence.min_hits) || 3) + '"></label>' +
          '<label>window_seconds <input id="rf-window" type="number" step="0.1" value="' + esc((rule.persistence && rule.persistence.window_seconds) || 2) + '"></label>' +
          '<label>release_seconds <input id="rf-release" type="number" step="0.1" value="' + esc((rule.persistence && rule.persistence.release_seconds) || 1.5) + '"></label>' +
          '<label>cooldown seconds <input id="rf-cooldown" type="number" min="0" step="1" value="' + esc((rule.cooldown && rule.cooldown.seconds) || 60) + '"></label>' +
          '<label>cooldown scope <select id="rf-cooldown-scope">' + ['zone', 'subject', 'rule'].map(function (s) { return '<option value="' + s + '"' + (((rule.cooldown && rule.cooldown.scope) || 'zone') === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') + '</select></label>' +
          '<label>fresh clip every (s, 0 = off) <input id="rf-max-event" type="number" min="0" step="1" value="' + esc(rule.max_event_seconds || 0) + '" placeholder="off"></label>' +
          '<label>min_score <input id="rf-min-score" type="number" min="0" max="1" step="0.01" value="' + esc(rule.min_score !== undefined ? rule.min_score : 0.6) + '"></label>' +
          '<label>max_alerts_per_hour <input id="rf-max-alerts" type="number" min="0" step="1" value="' + esc(rule.max_alerts_per_hour || '') + '" placeholder="unlimited"></label>' +
          '<label>escalate_after_seconds <input id="rf-escalate" type="number" min="0" step="1" value="' + esc(rule.escalate_after_seconds || '') + '" placeholder="off"></label>' +
          '</div>' +
          '<div class="btn-row" style="margin-top:10px">' +
          '<button type="button" class="btn primary small" id="rf-save">Save rule to draft</button>' +
          '<button type="button" class="btn ghost small" id="rf-cancel">Cancel</button>' +
          '</div>';
      } else if (list.length > 0) {
        html += '<p class="muted small">Select a rule above to edit it, or add a new rule.</p>';
      }
      panel.innerHTML = html;

      var addBtn = $id('ed-add-rule');
      if (addBtn) {
        addBtn.addEventListener('click', function () {
          if (zones().length === 0) { SS.toast('Add a zone before creating rules', true); return; }
          var ids = list.map(function (r) { return r.id; });
          var channels = Object.keys(SS.state.draftDoc.alert_channels || {});
          editor.ruleDraft = {
            id: uniqueId(ids, 'rule'),
            name: 'New watch',
            type: 'zone_presence',
            enabled: true,
            severity: 'high',
            zones: [zones()[0].id],
            target_classes: ['*'],
            schedule: 'always',
            params: { min_dwell_seconds: 0 },
            persistence: { min_hits: 2, window_seconds: 2.0, release_seconds: 1.5 },
            cooldown: { seconds: 10, scope: 'zone' },
            notify: channels.length > 0 ? [channels[0]] : [],
            min_score: 0.6,
            max_event_seconds: 10
          };
          editor.ruleIndex = -1;
          renderPanel();
        });
      }
      var ruleList = $id('ed-rule-list');
      if (ruleList) {
        ruleList.addEventListener('click', function (event) {
          var item = event.target.closest('[data-rule-index]');
          if (!item) { return; }
          var index = Number(item.dataset.ruleIndex);
          if (isNaN(index) || index < 0 || index >= list.length) { return; }
          editor.ruleDraft = SS.clone(list[index]);
          editor.ruleIndex = index;
          renderPanel();
        });
      }
      if (!editor.ruleDraft) { return; }
      var draftRule = editor.ruleDraft;
      var saveBtn = $id('rf-save');
      if (saveBtn) {
        saveBtn.addEventListener('click', function () {
          var idValue = slug($id('rf-id').value);
          if (!idValue) { SS.toast('Rule id is required', true); return; }
          var duplicate = list.some(function (r, index) { return r.id === idValue && index !== editor.ruleIndex; });
          if (duplicate) { SS.toast('Another rule already uses id “' + idValue + '”', true); return; }
          var selectedZones = [];
          panel.querySelectorAll('[data-rf-zone]').forEach(function (box) { if (box.checked) { selectedZones.push(box.dataset.rfZone); } });
          var selectedChannels = [];
          panel.querySelectorAll('[data-rf-channel]').forEach(function (box) { if (box.checked) { selectedChannels.push(box.dataset.rfChannel); } });
          var params = {};
          panel.querySelectorAll('[data-param]').forEach(function (input) {
            if (String(input.value).trim() !== '') {
              var number = Number(input.value);
              if (isFinite(number)) { params[input.dataset.param] = number; }
            }
          });
          var updated = {
            id: idValue,
            name: $id('rf-name').value.trim() || idValue,
            type: $id('rf-type').value,
            enabled: $id('rf-enabled').checked,
            severity: $id('rf-severity').value,
            zones: selectedZones,
            target_classes: $id('rf-classes').value.split(',').map(function (s) { return s.trim(); }).filter(Boolean),
            schedule: $id('rf-schedule').value,
            params: params,
            persistence: {
              min_hits: Math.max(1, Number($id('rf-min-hits').value) || 1),
              window_seconds: Math.max(0.1, Number($id('rf-window').value) || 2),
              release_seconds: Math.max(0, Number($id('rf-release').value) || 1.5)
            },
            cooldown: {
              seconds: Math.max(0, Number($id('rf-cooldown').value) || 0),
              scope: $id('rf-cooldown-scope').value
            },
            notify: selectedChannels,
            min_score: Number($id('rf-min-score').value) || 0.6
          };
          var maxAlerts = $id('rf-max-alerts').value.trim();
          if (maxAlerts !== '' && Number(maxAlerts) > 0) { updated.max_alerts_per_hour = Math.round(Number(maxAlerts)); }
          var escalate = $id('rf-escalate').value.trim();
          if (escalate !== '' && Number(escalate) > 0) { updated.escalate_after_seconds = Number(escalate); }
          var maxEvent = $id('rf-max-event') ? $id('rf-max-event').value.trim() : '';
          if (maxEvent !== '' && Number(maxEvent) > 0) { updated.max_event_seconds = Number(maxEvent); }
          pushUndo();
          var list2 = rules();
          if (editor.ruleIndex >= 0 && editor.ruleIndex < list2.length) {
            list2[editor.ruleIndex] = updated;
          } else {
            list2.push(updated);
          }
          editor.ruleDraft = null;
          editor.ruleIndex = -1;
          SS.markDirty();
          hint('Rule saved to draft.');
          renderPanel();
        });
      }
      var cancelBtn = $id('rf-cancel');
      if (cancelBtn) {
        cancelBtn.addEventListener('click', function () { editor.ruleDraft = null; editor.ruleIndex = -1; renderPanel(); });
      }
      if (ruleList) {
        // Add per-rule delete action inside list via context: handled by right side buttons below list.
      }
      if (list.length > 0) {
        // Append delete buttons for each rule inside list items (keep markup simple).
        var items = panel.querySelectorAll('[data-rule-index]');
        items.forEach(function (item) {
          var index = Number(item.dataset.ruleIndex);
          var del = document.createElement('button');
          del.type = 'button';
          del.className = 'btn small danger';
          del.textContent = 'Delete';
          del.addEventListener('click', async function (event) {
            event.stopPropagation();
            if (!(await SS.confirmDialog('Delete rule “' + (list[index].name || list[index].id) + '”?', { title: 'Delete rule', okLabel: 'Delete rule', danger: true }))) { return; }
            pushUndo();
            var list2 = rules();
            list2.splice(index, 1);
            editor.ruleDraft = null;
            editor.ruleIndex = -1;
            SS.markDirty();
            renderPanel();
          });
          item.appendChild(del);
        });
      }
    }

    function startAddZone() {
      editor.tool = 'zone';
      editor.pending = [];
      editor.pendingDirection = null;
      updateToolbar();
      hint('Click on the image to add corners for the new zone. Double-click or press “Finish polygon” when done.');
    }
    function startAddMask() {
      editor.tool = 'mask';
      editor.pending = [];
      editor.pendingDirection = null;
      updateToolbar();
      hint('Click on the image to outline the privacy mask area. Double-click or press “Finish polygon” when done.');
    }
    function startDirection() {
      var zone = selectedZone();
      if (!zone) { SS.toast('Select a zone first', true); return; }
      editor.tool = 'direction';
      editor.pending = null;
      editor.pendingDirection = [];
      updateToolbar();
      hint('Click the starting point (where traffic should come from), then the arrow direction point.');
    }
    function finishPending() {
      if (!editor.pending || editor.pending.length < 3) {
        if (editor.pending) { SS.toast('A polygon needs at least 3 corners', true); }
        return;
      }
      pushUndo();
      var points = editor.pending.map(function (p) { return [round3(p[0]), round3(p[1])]; });
      if (editor.tool === 'mask') {
        var maskIds = masks().map(function (m) { return m.id; });
        var mask = { id: uniqueId(maskIds, 'mask'), polygon: points, exclude_from_analysis: false, exclude_from_evidence: true };
        masks().push(mask);
        editor.selected = { type: 'mask', id: mask.id };
        editor.tab = 'masks';
        hint('Privacy mask added (draft). Drag its corners to adjust.');
      } else {
        var zoneIds = zones().map(function (z) { return z.id; });
        var color = ZONE_COLORS[zones().length % ZONE_COLORS.length];
        var zone = { id: uniqueId(zoneIds, 'zone'), name: 'Zone ' + (zones().length + 1), polygon: points, color: color, severity_hint: 'high' };
        zones().push(zone);
        editor.selected = { type: 'zone', id: zone.id };
        editor.tab = 'zones';
        hint('Zone added (draft). Drag its corners to adjust.');
      }
      editor.pending = null;
      editor.tool = 'select';
      SS.markDirty();
      updateToolbar(); draw(); renderPanel();
    }

    function polygonAt(points, nx, ny) {
      var inside = false;
      for (var i = 0, j = points.length - 1; i < points.length; j = i++) {
        var xi = points[i][0], yi = points[i][1], xj = points[j][0], yj = points[j][1];
        var intersect = ((yi > ny) !== (yj > ny)) && (nx < ((xj - xi) * (ny - yi)) / (yj - yi) + xi);
        if (intersect) { inside = !inside; }
      }
      return inside;
    }
    function vertexHit(points, px, py) {
      for (var i = 0; i < points.length; i++) {
        var p = toPixel(points[i]);
        if (Math.hypot(p.x - px, p.y - py) <= 12) { return i; }
      }
      return -1;
    }
    function activePolygon() {
      var zone = selectedZone();
      if (zone && editor.selected.type === 'zone') { return { type: 'zone', item: zone, points: zone.polygon }; }
      var mask = selectedMask();
      if (mask) { return { type: 'mask', item: mask, points: mask.polygon }; }
      return null;
    }

    canvas.addEventListener('mousedown', function (event) {
      if (event.button !== 0) { return; }
      var p = eventPoint(event);
      if (editor.tool === 'zone' || editor.tool === 'mask') {
        editor.pending = editor.pending || [];
        editor.pending.push(toNormalized(event));
        draw();
        return;
      }
      if (editor.tool === 'direction') {
        var zone = selectedZone();
        if (!zone) { editor.tool = 'select'; return; }
        editor.pendingDirection = editor.pendingDirection || [];
        editor.pendingDirection.push(toNormalized(event));
        if (editor.pendingDirection.length === 1) {
          hint('Now click the point the arrow should point to (the allowed flow direction).');
        } else {
          pushUndo();
          var tolerance = zone.direction && zone.direction.tolerance_deg !== undefined ? zone.direction.tolerance_deg : 30;
          zone.direction = {
            from: [editor.pendingDirection[0][0], editor.pendingDirection[0][1]],
            to: [editor.pendingDirection[1][0], editor.pendingDirection[1][1]],
            tolerance_deg: tolerance
          };
          editor.pendingDirection = null;
          editor.tool = 'select';
          SS.markDirty();
          hint('Direction arrow saved (draft).');
          updateToolbar(); draw(); renderPanel();
        }
        draw();
        return;
      }
      // Select / drag tool.
      var active = activePolygon();
      if (active) {
        var hit = vertexHit(active.points, p.x, p.y);
        if (hit >= 0) {
          pushUndo();
          editor.drag = { type: active.type, id: active.item.id, index: hit };
          return;
        }
      }
      // Pick top-most polygon under the cursor: masks first, then zones.
      var nx = (p.x - view.x) / view.w;
      var ny = (p.y - view.y) / view.h;
      if (nx < 0 || nx > 1 || ny < 0 || ny > 1) { return; }
      var found = null;
      masks().forEach(function (mask) {
        if (polygonAt(mask.polygon || [], nx, ny)) { found = { type: 'mask', id: mask.id }; }
      });
      if (!found) {
        zones().forEach(function (zoneItem) {
          if (polygonAt(zoneItem.polygon || [], nx, ny)) { found = { type: 'zone', id: zoneItem.id }; }
        });
      }
      editor.selected = found;
      if (found) { editor.tab = found.type === 'mask' ? 'masks' : 'zones'; }
      draw();
      renderPanel();
    });

    canvas.addEventListener('mousemove', function (event) {
      if (!editor.drag) { return; }
      var points;
      if (editor.drag.type === 'zone') {
        var zone = zones().filter(function (z) { return z.id === editor.drag.id; })[0];
        points = zone ? zone.polygon : null;
      } else {
        var mask = masks().filter(function (m) { return m.id === editor.drag.id; })[0];
        points = mask ? mask.polygon : null;
      }
      if (!points || editor.drag.index >= points.length) { editor.drag = null; return; }
      points[editor.drag.index] = toNormalized(event);
      draw();
    });

    function endDrag() {
      if (!editor.drag) { return; }
      editor.drag = null;
      SS.markDirty();
      draw();
      renderPanel();
    }
    canvas.addEventListener('mouseup', endDrag);
    canvas.addEventListener('mouseleave', endDrag);

    canvas.addEventListener('dblclick', function (event) {
      event.preventDefault();
      if (editor.tool === 'zone' || editor.tool === 'mask') { finishPending(); }
    });

    canvas.addEventListener('contextmenu', function (event) {
      event.preventDefault();
      var active = activePolygon();
      if (!active) { return; }
      var p = eventPoint(event);
      var hit = vertexHit(active.points, p.x, p.y);
      if (hit < 0) { return; }
      if (active.points.length <= 3) { SS.toast('A polygon needs at least 3 vertices', true); return; }
      pushUndo();
      active.points.splice(hit, 1);
      SS.markDirty();
      draw();
      renderPanel();
    });

    $id('ed-tool-select').addEventListener('click', function () { editor.tool = 'select'; editor.pending = null; editor.pendingDirection = null; hint(''); updateToolbar(); draw(); });
    $id('ed-tool-zone').addEventListener('click', startAddZone);
    $id('ed-tool-mask').addEventListener('click', startAddMask);
    $id('ed-tool-direction').addEventListener('click', startDirection);
    $id('ed-finish').addEventListener('click', finishPending);
    $id('ed-undo').addEventListener('click', function () {
      if (editor.undo.length === 0) { SS.toast('Nothing to undo'); return; }
      SS.state.draftDoc = editor.undo.pop();
      var cam = cameraById(SS.state.draftDoc, editor.cameraId);
      if (!cam) { editor.cameraId = SS.state.draftDoc.cameras[0].id; }
      editor.selected = null;
      editor.pending = null;
      editor.pendingDirection = null;
      SS.markDirty();
      hint('Undone.');
      mountCamera(true);
    });
    $id('ed-snapshot').addEventListener('click', function () { loadSnapshot(true); });

    $id('ed-tabs').addEventListener('click', function (event) {
      var button = event.target.closest('[data-tab]');
      if (!button) { return; }
      editor.tab = button.dataset.tab;
      editor.ruleDraft = null;
      editor.ruleIndex = -1;
      renderPanel();
    });

    function mountCamera(forceSnapshot) {
      setAspect();
      draw();
      renderPanel();
      updateToolbar();
      loadSnapshot(!!forceSnapshot);
    }

    async function loadSnapshot(force) {
      var cameraId = editor.cameraId;
      if (!cameraId) { return; }
      if (!force && editor.snapshotFor === cameraId) { setAspect(); draw(); return; }
      if (editor.snapshotUrl) { try { URL.revokeObjectURL(editor.snapshotUrl); } catch (err) { /* ignore */ } }
      editor.snapshotUrl = null;
      editor.snapshotImg = null;
      editor.snapshotFailed = false;
      editor.snapshotFor = null;
      hint('Loading snapshot for ' + cameraId + '…');
      try {
        var result = await SS.api('POST', '/api/cameras/' + encodeURIComponent(cameraId) + '/snapshot', null, { blob: true });
        if (editor.cameraId !== cameraId) { return; }
        var url = URL.createObjectURL(result.blob);
        var img = new Image();
        img.onload = function () {
          if (editor.cameraId !== cameraId) { URL.revokeObjectURL(url); return; }
          editor.snapshotUrl = url;
          editor.snapshotImg = img;
          editor.snapshotFor = cameraId;
          setAspect();
          draw();
          hint('Snapshot loaded. Click “Select / Move” to drag corners. Changes go into the draft until you apply them.');
        };
        img.onerror = function () {
          URL.revokeObjectURL(url);
          editor.snapshotFailed = true;
          editor.snapshotFor = cameraId;
          setAspect(); draw();
          hint('Snapshot could not be decoded — using the camera frame aspect ratio.');
        };
        img.src = url;
      } catch (err) {
        if (editor.cameraId !== cameraId) { return; }
        editor.snapshotFailed = true;
        editor.snapshotFor = cameraId;
        setAspect(); draw();
        hint('Snapshot unavailable (' + (err.message || 'camera offline') + ') — using the camera frame aspect ratio.');
      }
    }

    cameraSelect.addEventListener('change', function () {
      editor.cameraId = cameraSelect.value;
      editor.selected = null;
      editor.pending = null;
      editor.pendingDirection = null;
      editor.ruleDraft = null;
      editor.ruleIndex = -1;
      editor.tool = 'select';
      editor.snapshotFor = null;
      mountCamera(false);
    });

    SS.state.pageCleanup = function () {
      if (editor.snapshotUrl) { try { URL.revokeObjectURL(editor.snapshotUrl); } catch (err) { /* ignore */ } }
      editor.snapshotUrl = null;
      editor.snapshotImg = null;
      editor.snapshotFor = null;
    };

    mountCamera(false);
  }

  // ---------------------------------------------------------------------------
  // Cameras & streams config page
  // ---------------------------------------------------------------------------
  async function renderConfigCameras(container) {
    var shell = await SS.configShell(container);
    var body = shell.body;
    var editorState = SS.state.configCameraDraft;

    function render() {
      var doc = SS.state.draftDoc;
      if (!Array.isArray(doc.cameras)) { doc.cameras = []; }
      var html = '<div class="card"><div class="section-title"><h2>Cameras &amp; streams</h2>' +
        '<button type="button" class="btn small primary" id="cam-add">Add camera</button></div>' +
        '<div class="table-wrap"><table><thead><tr><th>Id</th><th>Name</th><th>Enabled</th><th>Stream</th><th></th></tr></thead><tbody>';
      doc.cameras.forEach(function (cam, index) {
        var stream = cam.stream || {};
        html += '<tr><td class="mono">' + esc(cam.id) + '</td><td>' + esc(cam.name || '') + '</td>' +
          '<td>' + (cam.enabled ? '<span class="badge good">enabled</span>' : '<span class="badge">disabled</span>') + '</td>' +
          '<td class="small">' + esc(stream.transport || 'tcp') + ' • ' + esc(stream.analysis_width || 1280) + '×' + esc(stream.analysis_height || 720) +
          (stream.url_env ? ' • env ' + esc(stream.url_env) : '') + '</td>' +
          '<td class="right nowrap"><button type="button" class="btn small" data-cam-edit="' + index + '">Edit</button> ' +
          '<button type="button" class="btn small danger" data-cam-delete="' + index + '">Delete</button></td></tr>';
      });
      if (doc.cameras.length === 0) { html += '<tr><td colspan="5" class="empty">No cameras configured.</td></tr>'; }
      html += '</tbody></table></div></div>';

      if (editorState) {
        var cam = editorState.index >= 0 ? doc.cameras[editorState.index] : editorState.draft;
        if (cam) {
          var stream = cam.stream || (cam.stream = {});
          html += '<div class="card"><h2>' + (editorState.index >= 0 ? 'Edit camera' : 'New camera') + '</h2>' +
            '<div class="form-grid">' +
            '<label>Camera id (slug) <input id="cf-id" value="' + esc(cam.id || '') + '"' + (editorState.index >= 0 ? ' disabled' : '') + '></label>' +
            '<label>Name <input id="cf-name" value="' + esc(cam.name || '') + '"></label>' +
            '<label class="inline"><input type="checkbox" id="cf-enabled"' + (cam.enabled ? ' checked' : '') + '> Enabled</label>' +
            '<label>Transport <select id="cf-transport"><option value="tcp"' + ((stream.transport || 'tcp') === 'tcp' ? ' selected' : '') + '>tcp</option><option value="udp"' + (stream.transport === 'udp' ? ' selected' : '') + '>udp</option></select></label>' +
            '<label>Analysis width <input id="cf-width" type="number" min="160" max="3840" value="' + esc(stream.analysis_width || 1280) + '"></label>' +
            '<label>Analysis height <input id="cf-height" type="number" min="120" max="2160" value="' + esc(stream.analysis_height || 720) + '"></label>' +
            '<label>Stall timeout (s) <input id="cf-stall" type="number" min="1" step="0.5" value="' + esc(stream.stall_timeout_seconds || 8) + '"></label>' +
            '<label>Reconnect backoff (s, comma separated) <input id="cf-backoff" value="' + esc((stream.reconnect_backoff_seconds || [1, 2, 5, 10, 30]).join(', ')) + '"></label>' +
            '<label>URL environment variable (recommended) <input id="cf-url-env" value="' + esc(stream.url_env || '') + '" placeholder="e.g. SAFE_SENTINEL_CAM_1_URL"></label>' +
            '<label class="span-all">RTSP URL (literal — avoid storing credentials here; use the env variable when possible)' +
            '<input id="cf-url" value="' + esc(stream.url || '') + '" placeholder="' + (stream.url_env ? 'leave blank when using the environment variable' : 'rtsp://user:pass@host/stream') + '"></label>' +
            '<div class="span-all form-note">The API never returns raw camera URLs. “***REDACTED***” in a URL or credential is preserved unchanged if you do not edit it.</div>' +
            '</div><div class="btn-row" style="margin-top:10px">' +
            '<button type="button" class="btn primary small" id="cf-save">Save to draft</button>' +
            '<button type="button" class="btn ghost small" id="cf-cancel">Cancel</button></div></div>';
        }
      }
      body.innerHTML = html;

      var addBtn = $id('cam-add');
      if (addBtn) {
        addBtn.addEventListener('click', function () {
          var ids = doc.cameras.map(function (c) { return c.id; });
          editorState = SS.state.configCameraDraft = {
            index: -1,
            draft: {
              id: uniqueId(ids, 'camera'),
              name: 'New camera',
              enabled: true,
              stream: { url: '', transport: 'tcp', analysis_width: 640, analysis_height: 360, stall_timeout_seconds: 8, reconnect_backoff_seconds: [1, 2, 5, 10, 30] },
              privacy_masks: [],
              zones: [],
              rules: []
            }
          };
          render();
        });
      }
      body.querySelectorAll('[data-cam-edit]').forEach(function (button) {
        button.addEventListener('click', function () {
          editorState = SS.state.configCameraDraft = { index: Number(button.dataset.camEdit), draft: null };
          render();
        });
      });
      body.querySelectorAll('[data-cam-delete]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var index = Number(button.dataset.camDelete);
          var cam = doc.cameras[index];
          if (!cam || !(await SS.confirmDialog('Delete camera “' + (cam.name || cam.id) + '”? Its zones and rules will be removed too.', { title: 'Delete camera', okLabel: 'Delete camera', danger: true }))) { return; }
          SS.pushConfigUndo();
          doc.cameras.splice(index, 1);
          editorState = SS.state.configCameraDraft = null;
          SS.markDirty();
          render();
        });
      });
      var saveBtn = $id('cf-save');
      if (saveBtn && editorState) {
        saveBtn.addEventListener('click', function () {
          var cam = editorState.index >= 0 ? doc.cameras[editorState.index] : editorState.draft;
          if (!cam) { return; }
          var idValue = editorState.index >= 0 ? cam.id : slug($id('cf-id').value);
          if (!idValue) { SS.toast('Camera id is required', true); return; }
          if (editorState.index < 0 && doc.cameras.some(function (c) { return c.id === idValue; })) {
            SS.toast('Another camera already uses id “' + idValue + '”', true); return;
          }
          var stream = cam.stream || (cam.stream = {});
          var urlEnv = $id('cf-url-env').value.trim();
          var url = $id('cf-url').value.trim();
          if (urlEnv) { stream.url_env = urlEnv; delete stream.url; }
          else if (url) { stream.url = url; delete stream.url_env; }
          else { delete stream.url_env; delete stream.url; }
          stream.transport = $id('cf-transport').value;
          stream.analysis_width = Math.max(160, Number($id('cf-width').value) || 1280);
          stream.analysis_height = Math.max(120, Number($id('cf-height').value) || 720);
          stream.stall_timeout_seconds = Math.max(1, Number($id('cf-stall').value) || 8);
          stream.reconnect_backoff_seconds = $id('cf-backoff').value.split(',').map(function (s) { return Number(s.trim()); }).filter(function (n) { return isFinite(n) && n > 0; });
          if (stream.reconnect_backoff_seconds.length === 0) { stream.reconnect_backoff_seconds = [1, 2, 5, 10, 30]; }
          if (editorState.index >= 0) {
            SS.pushConfigUndo();
          } else {
            SS.pushConfigUndo();
            cam.id = idValue;
            doc.cameras.push(cam);
          }
          cam.name = $id('cf-name').value.trim() || idValue;
          cam.enabled = $id('cf-enabled').checked;
          editorState = SS.state.configCameraDraft = null;
          SS.markDirty();
          render();
        });
      }
      var cancelBtn = $id('cf-cancel');
      if (cancelBtn) { cancelBtn.addEventListener('click', function () { editorState = SS.state.configCameraDraft = null; render(); }); }
    }
    render();
  }

  // ---------------------------------------------------------------------------
  // Schedules config page
  // ---------------------------------------------------------------------------
  async function renderSchedulesPage(container) {
    var shell = await SS.configShell(container);
    var body = shell.body;
    var editorState = SS.state.configScheduleDraft;

    function render() {
      var doc = SS.state.draftDoc;
      if (!Array.isArray(doc.schedules)) { doc.schedules = []; }
      var html = '<div class="card"><div class="section-title"><h2>Schedules</h2>' +
        '<button type="button" class="btn small primary" id="sch-add">Add schedule</button></div>' +
        '<div class="table-wrap"><table><thead><tr><th>Id</th><th>Timezone</th><th>Pattern</th><th></th></tr></thead><tbody>';
      doc.schedules.forEach(function (schedule, index) {
        var pattern = schedule.full_day ? 'Full day' : (schedule.windows || []).map(function (w) { return w.start + '–' + w.end; }).join(', ');
        html += '<tr><td class="mono">' + esc(schedule.id) + '</td><td>' + esc(schedule.timezone) + '</td>' +
          '<td class="small">' + esc(pattern) + ' • ' + esc((schedule.days || []).join(',')) + '</td>' +
          '<td class="right nowrap"><button type="button" class="btn small" data-sch-edit="' + index + '">Edit</button> ' +
          '<button type="button" class="btn small danger" data-sch-delete="' + index + '">Delete</button></td></tr>';
      });
      if (doc.schedules.length === 0) { html += '<tr><td colspan="4" class="empty">No schedules yet. Rules can always use the reserved “always” schedule.</td></tr>'; }
      html += '</tbody></table></div></div>';

      if (editorState) {
        var sch = editorState.draft;
        var windows = sch.windows && sch.windows.length > 0 ? sch.windows : [{ start: '22:00', end: '06:00' }];
        html += '<div class="card"><h2>' + (editorState.index >= 0 ? 'Edit schedule' : 'New schedule') + '</h2>' +
          '<div class="form-grid">' +
          '<label>Id (slug) <input id="sf-id" value="' + esc(sch.id || '') + '"' + (editorState.index >= 0 ? ' disabled' : '') + '></label>' +
          '<label>Timezone (IANA) <input id="sf-tz" value="' + esc(sch.timezone || 'UTC') + '" placeholder="e.g. Asia/Kolkata"></label>' +
          '<label class="inline"><input type="checkbox" id="sf-full-day"' + (sch.full_day ? ' checked' : '') + '> Full day</label>' +
          '<div class="span-all"><span class="muted small">Days (overnight windows use the start day)</span><div class="checkbox-row">' +
          DAYS.map(function (pair) {
            var checked = !sch.days || sch.days.indexOf(pair[0]) !== -1;
            return '<label class="inline"><input type="checkbox" data-sf-day="' + pair[0] + '"' + (checked ? ' checked' : '') + '> ' + pair[1] + '</label>';
          }).join('') + '</div></div>' +
          '<div class="span-all"><span class="muted small">Time windows</span><div id="sf-windows">' +
          windows.map(function (w, i) {
            return '<div class="inline-fields" data-sf-window="' + i + '" style="margin-top:6px">' +
              '<label>Start <input type="time" data-sf-start value="' + esc(w.start || '22:00') + '"></label>' +
              '<label>End <input type="time" data-sf-end value="' + esc(w.end || '06:00') + '"></label>' +
              '<button type="button" class="btn small ghost" data-sf-remove-window="' + i + '">Remove</button></div>';
          }).join('') +
          '</div><button type="button" class="btn small" id="sf-add-window" style="margin-top:6px">Add window</button></div>' +
          '<label>Excluded dates (YYYY-MM-DD, comma separated) <input id="sf-exclude" value="' + esc((sch.exclude_dates || []).join(', ')) + '"></label>' +
          '<label>Included dates (YYYY-MM-DD, comma separated) <input id="sf-include" value="' + esc((sch.include_dates || []).join(', ')) + '"></label>' +
          '<label>Calendar <select id="sf-calendar"><option value="">None</option><option value="site_holidays"' + (sch.calendar === 'site_holidays' ? ' selected' : '') + '>Site holidays</option></select></label>' +
          '<label>Calendar mode <select id="sf-calendar-mode"><option value="exclude"' + ((sch.calendar_mode || 'exclude') === 'exclude' ? ' selected' : '') + '>Exclude holidays</option><option value="include_only"' + (sch.calendar_mode === 'include_only' ? ' selected' : '') + '>Include holidays only</option></select></label>' +
          '</div><div class="btn-row" style="margin-top:10px">' +
          '<button type="button" class="btn primary small" id="sf-save">Save to draft</button>' +
          '<button type="button" class="btn ghost small" id="sf-cancel">Cancel</button></div></div>';
      }
      body.innerHTML = html;

      var addBtn = $id('sch-add');
      if (addBtn) {
        addBtn.addEventListener('click', function () {
          var ids = doc.schedules.map(function (s) { return s.id; });
          editorState = SS.state.configScheduleDraft = {
            index: -1,
            draft: { id: uniqueId(ids, 'schedule'), timezone: (doc.site && doc.site.timezone) || 'UTC', days: DAYS.map(function (p) { return p[0]; }), windows: [{ start: '22:00', end: '06:00' }] }
          };
          render();
        });
      }
      body.querySelectorAll('[data-sch-edit]').forEach(function (button) {
        button.addEventListener('click', function () {
          editorState = SS.state.configScheduleDraft = { index: Number(button.dataset.schEdit), draft: SS.clone(doc.schedules[Number(button.dataset.schEdit)]) };
          render();
        });
      });
      body.querySelectorAll('[data-sch-delete]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var index = Number(button.dataset.schDelete);
          if (!doc.schedules[index] || !(await SS.confirmDialog('Delete schedule “' + doc.schedules[index].id + '”?', { title: 'Delete schedule', okLabel: 'Delete schedule', danger: true }))) { return; }
          SS.pushConfigUndo();
          doc.schedules.splice(index, 1);
          editorState = SS.state.configScheduleDraft = null;
          SS.markDirty();
          render();
        });
      });
      if (!editorState) { return; }
      var addWindow = $id('sf-add-window');
      if (addWindow) {
        addWindow.addEventListener('click', function () {
          var rows = body.querySelectorAll('[data-sf-window]');
          var win = [];
          rows.forEach(function (row) {
            win.push({ start: row.querySelector('[data-sf-start]').value || '22:00', end: row.querySelector('[data-sf-end]').value || '06:00' });
          });
          win.push({ start: '22:00', end: '06:00' });
          editorState.draft.windows = win;
          render();
        });
      }
      body.querySelectorAll('[data-sf-remove-window]').forEach(function (button) {
        button.addEventListener('click', function () {
          var rows = body.querySelectorAll('[data-sf-window]');
          var win = [];
          rows.forEach(function (row, i) {
            if (i !== Number(button.dataset.sfRemoveWindow)) {
              win.push({ start: row.querySelector('[data-sf-start]').value || '22:00', end: row.querySelector('[data-sf-end]').value || '06:00' });
            }
          });
          editorState.draft.windows = win;
          render();
        });
      });
      var saveBtn = $id('sf-save');
      if (saveBtn) {
        saveBtn.addEventListener('click', function () {
          var draft = editorState.draft;
          var idValue = editorState.index >= 0 ? draft.id : slug($id('sf-id').value);
          if (!idValue || idValue === 'always') { SS.toast('Schedule id is required and cannot be “always”', true); return; }
          if (editorState.index < 0 && doc.schedules.some(function (s) { return s.id === idValue; })) { SS.toast('Another schedule already uses that id', true); return; }
          var days = [];
          body.querySelectorAll('[data-sf-day]').forEach(function (box) { if (box.checked) { days.push(box.dataset.sfDay); } });
          var windows = [];
          body.querySelectorAll('[data-sf-window]').forEach(function (row) {
            windows.push({ start: row.querySelector('[data-sf-start]').value || '22:00', end: row.querySelector('[data-sf-end]').value || '06:00' });
          });
          var splitList = function (text) {
            return String(text || '').split(/[,\s]+/).map(function (s) { return s.trim(); }).filter(Boolean);
          };
          var updated = {
            id: idValue,
            timezone: $id('sf-tz').value.trim() || 'UTC',
            days: days
          };
          var fullDay = $id('sf-full-day').checked;
          if (fullDay) { updated.full_day = true; }
          else {
            if (windows.length > 0) { updated.windows = windows; }
          }
          var exclude = splitList($id('sf-exclude').value);
          var include = splitList($id('sf-include').value);
          if (exclude.length > 0) { updated.exclude_dates = exclude; }
          if (include.length > 0) { updated.include_dates = include; }
          var calendar = $id('sf-calendar').value;
          if (calendar) { updated.calendar = calendar; updated.calendar_mode = $id('sf-calendar-mode').value; }
          SS.pushConfigUndo();
          if (editorState.index >= 0) { doc.schedules[editorState.index] = updated; } else { doc.schedules.push(updated); }
          editorState = SS.state.configScheduleDraft = null;
          SS.markDirty();
          render();
        });
      }
      var cancelBtn = $id('sf-cancel');
      if (cancelBtn) { cancelBtn.addEventListener('click', function () { editorState = SS.state.configScheduleDraft = null; render(); }); }
    }
    render();
  }

  // ---------------------------------------------------------------------------
  // Alert channels + outbox page
  // ---------------------------------------------------------------------------
  async function renderChannelsPage(container) {
    var shell = await SS.configShell(container);
    var body = shell.body;
    var editorState = SS.state.configChannelDraft;

    function render() {
      var doc = SS.state.draftDoc;
      if (!doc.alert_channels || typeof doc.alert_channels !== 'object') { doc.alert_channels = {}; }
      var channelIds = Object.keys(doc.alert_channels);
      var html = '<div class="card"><div class="section-title"><h2>Alert channels</h2>' +
        '<button type="button" class="btn small primary" id="ch-add">Add channel</button></div>' +
        '<div class="table-wrap"><table><thead><tr><th>Id</th><th>Type</th><th>Min severity</th><th>Snapshot / clip</th><th></th></tr></thead><tbody>';
      channelIds.forEach(function (id) {
        var ch = doc.alert_channels[id] || {};
        html += '<tr><td class="mono">' + esc(id) + '</td><td>' + esc(ch.type || '') + '</td><td>' + esc(ch.min_severity || 'low') + '</td>' +
          '<td class="small">' + (ch.attach_snapshot !== false ? 'snapshot' : 'text') + (ch.send_clip_followup ? ' + clip' : '') + '</td>' +
          '<td class="right nowrap"><button type="button" class="btn small" data-ch-edit="' + esc(id) + '">Edit</button> ' +
          '<button type="button" class="btn small" data-ch-test="' + esc(id) + '">Test send</button> ' +
          '<button type="button" class="btn small danger" data-ch-delete="' + esc(id) + '">Delete</button></td></tr>';
      });
      if (channelIds.length === 0) { html += '<tr><td colspan="5" class="empty">No alert channels configured. Rules notify through these channels.</td></tr>'; }
      html += '</tbody></table></div><div id="ch-test-result" style="margin-top:8px"></div></div>';

      if (editorState) {
        var ch = editorState.draft;
        var type = ch.type || 'webhook';
        var scheduleIds = (doc.schedules || []).map(function (s) { return s.id; });
        html += '<div class="card"><h2>' + (editorState.id ? 'Edit channel' : 'New channel') + '</h2><div class="form-grid">' +
          '<label>Channel id (slug) <input id="chf-id" value="' + esc(editorState.id || '') + '"' + (editorState.id ? ' disabled' : '') + '></label>' +
          '<label>Type <select id="chf-type"><option value="webhook"' + (type === 'webhook' ? ' selected' : '') + '>webhook</option><option value="telegram"' + (type === 'telegram' ? ' selected' : '') + '>telegram</option></select></label>' +
          '<label>Minimum severity <select id="chf-min-severity">' + ['low', 'medium', 'high', 'critical'].map(function (s) { return '<option value="' + s + '"' + ((ch.min_severity || 'low') === s ? ' selected' : '') + '>' + s + '</option>'; }).join('') + '</select></label>' +
          '<label>Quiet hours schedule <select id="chf-quiet"><option value="">None</option>' + scheduleIds.map(function (s) { return '<option value="' + esc(s) + '"' + (ch.quiet_hours_schedule === s ? ' selected' : '') + '>' + esc(s) + '</option>'; }).join('') + '</select></label>' +
          '<label>Timeout (s) <input id="chf-timeout" type="number" min="1" max="300" value="' + esc(ch.timeout_seconds || 10) + '"></label>' +
          '<label>Max attempts <input id="chf-attempts" type="number" min="1" max="20" value="' + esc(ch.max_attempts || 8) + '"></label>' +
          '<div class="span-all checkbox-row">' +
          '<label class="inline"><input type="checkbox" id="chf-attach"' + (ch.attach_snapshot !== false ? ' checked' : '') + '> Attach snapshot</label>' +
          '<label class="inline"><input type="checkbox" id="chf-clip"' + (ch.send_clip_followup ? ' checked' : '') + '> Send clip follow-up</label>' +
          '<label class="inline"><input type="checkbox" id="chf-close"' + (ch.notify_on_close ? ' checked' : '') + '> Notify on close</label>' +
          '</div>' +
          '<label class="span-all">Message template (optional — placeholders {site}, {camera}, {rule}, {severity}, {local_time}, {reason}, {event_id})' +
          '<textarea id="chf-template" placeholder="Leave empty for the default message">' + esc(ch.template || '') + '</textarea></label>';

        if (type === 'telegram') {
          html += '<label>Bot token env variable <input id="chf-tg-token-env" value="' + esc(ch.bot_token_env || '') + '" placeholder="e.g. SAFE_SENTINEL_TELEGRAM_BOT_TOKEN"></label>' +
            '<label>Bot token (literal — redacted) <input id="chf-tg-token" value="' + esc(ch.bot_token_secret || '') + '" autocomplete="off"></label>' +
            '<label>Chat id env variable <input id="chf-tg-chat-env" value="' + esc(ch.chat_id_env || '') + '" placeholder="e.g. SAFE_SENTINEL_TELEGRAM_CHAT_ID"></label>' +
            '<label>Chat id (literal) <input id="chf-tg-chat" value="' + esc(ch.chat_id !== undefined && ch.chat_id !== null ? ch.chat_id : '') + '"></label>';
        } else {
          html += '<label>Webhook URL env variable <input id="chf-wh-url-env" value="' + esc(ch.url_env || '') + '" placeholder="e.g. SAFE_SENTINEL_ERP_WEBHOOK_URL"></label>' +
            '<label>Webhook URL (literal) <input id="chf-wh-url" value="' + esc(ch.url || '') + '" placeholder="https://example.test/hook"></label>' +
            '<label>HMAC secret env variable <input id="chf-wh-secret-env" value="' + esc(ch.secret_env || '') + '" placeholder="e.g. SAFE_SENTINEL_ERP_WEBHOOK_SECRET"></label>' +
            '<label>HMAC secret (literal — redacted) <input id="chf-wh-secret" value="' + esc(ch.secret || '') + '" autocomplete="off"></label>' +
            '<label>Public base URL (optional, for snapshot/clip links) <input id="chf-wh-public" value="' + esc(ch.public_base_url || '') + '"></label>' +
            '<label class="inline"><input type="checkbox" id="chf-wh-b64"' + (ch.include_snapshot_base64 ? ' checked' : '') + '> Include snapshot as base64</label>' +
            '<label class="span-all">Custom headers (JSON object, optional) <textarea id="chf-wh-headers" placeholder="{ &quot;X-Custom&quot;: &quot;value&quot; }">' + esc(ch.headers ? JSON.stringify(ch.headers, null, 2) : '') + '</textarea></label>';
        }
        html += '</div><div class="btn-row" style="margin-top:10px">' +
          '<button type="button" class="btn primary small" id="chf-save">Save channel to draft</button>' +
          '<button type="button" class="btn ghost small" id="chf-cancel">Cancel</button></div></div>';
      }

      html += '<div class="card"><div class="section-title"><h2>Alert outbox</h2>' +
        '<span class="btn-row"><select id="ob-filter" style="width:auto"><option value="">All statuses</option>' +
        ['pending', 'sent', 'failed_retryable', 'failed_permanent', 'suppressed', 'cancelled'].map(function (s) { return '<option value="' + s + '">' + s + '</option>'; }).join('') +
        '</select><button type="button" class="btn small" id="ob-refresh">Refresh</button></span></div>' +
        '<div id="ob-summary" class="muted small"></div><div id="ob-table" class="table-wrap"></div></div>';
      body.innerHTML = html;

      var addBtn = $id('ch-add');
      if (addBtn) {
        addBtn.addEventListener('click', function () {
          editorState = SS.state.configChannelDraft = {
            id: '',
            draft: { id: '', type: 'webhook', min_severity: 'medium', attach_snapshot: true, send_clip_followup: false, notify_on_close: false, timeout_seconds: 10, max_attempts: 8 }
          };
          render();
        });
      }
      body.querySelectorAll('[data-ch-edit]').forEach(function (button) {
        button.addEventListener('click', function () {
          var id = button.dataset.chEdit;
          editorState = SS.state.configChannelDraft = { id: id, draft: SS.clone(doc.alert_channels[id] || {}) };
          render();
        });
      });
      body.querySelectorAll('[data-ch-delete]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var id = button.dataset.chDelete;
          if (!(await SS.confirmDialog('Delete alert channel “' + id + '”?', { title: 'Delete alert channel', okLabel: 'Delete channel', danger: true }))) { return; }
          SS.pushConfigUndo();
          delete doc.alert_channels[id];
          if (editorState && editorState.id === id) { editorState = SS.state.configChannelDraft = null; }
          SS.markDirty();
          render();
        });
      });
      body.querySelectorAll('[data-ch-test]').forEach(function (button) {
        button.addEventListener('click', async function () {
          var id = button.dataset.chTest;
          var target = $id('ch-test-result');
          target.innerHTML = '<span class="muted small">Sending test message through ' + SS.esc(id) + ' (uses the applied configuration)…</span>';
          try {
            var result = await SS.api('POST', '/api/alerts/test', { channel_id: id });
            target.innerHTML = result.ok
              ? '<div class="form-ok">Test sent through ' + SS.esc(id) + ' (HTTP ' + SS.esc(result.http_status) + ').</div>'
              : '<div class="form-error">Test failed: ' + SS.esc(result.error || result.status) + '</div>';
          } catch (err) {
            target.innerHTML = '<div class="form-error">' + SS.esc(err.message) + '</div>';
          }
        });
      });
      if (editorState) {
        var typeSelect = $id('chf-type');
        if (typeSelect) { typeSelect.addEventListener('change', function () { collectChannelForm(true); render(); }); }
        var saveBtn = $id('chf-save');
        if (saveBtn) {
          saveBtn.addEventListener('click', function () {
            var ok = collectChannelForm(false);
            if (!ok) { return; }
            var idValue = editorState.id || slug($id('chf-id').value);
            if (!idValue) { SS.toast('Channel id is required', true); return; }
            if (!editorState.id && doc.alert_channels[idValue]) { SS.toast('Another channel already uses that id', true); return; }
            SS.pushConfigUndo();
            doc.alert_channels[idValue] = editorState.draft;
            editorState = SS.state.configChannelDraft = null;
            SS.markDirty();
            render();
          });
        }
        var cancelBtn = $id('chf-cancel');
        if (cancelBtn) { cancelBtn.addEventListener('click', function () { editorState = SS.state.configChannelDraft = null; render(); }); }
      }
      $id('ob-refresh').addEventListener('click', loadOutbox);
      $id('ob-filter').addEventListener('change', loadOutbox);
      loadOutbox();
    }

    function collectChannelForm(keepEditor) {
      var draft = editorState.draft;
      var type = $id('chf-type').value;
      draft.type = type;
      draft.min_severity = $id('chf-min-severity').value;
      var quiet = $id('chf-quiet').value;
      if (quiet) { draft.quiet_hours_schedule = quiet; } else { delete draft.quiet_hours_schedule; }
      draft.timeout_seconds = Math.max(1, Math.min(300, Number($id('chf-timeout').value) || 10));
      draft.max_attempts = Math.max(1, Math.min(20, Number($id('chf-attempts').value) || 8));
      draft.attach_snapshot = $id('chf-attach').checked;
      draft.send_clip_followup = $id('chf-clip').checked;
      draft.notify_on_close = $id('chf-close').checked;
      var template = $id('chf-template').value;
      if (template.trim()) { draft.template = template; } else { delete draft.template; }
      if (type === 'telegram') {
        delete draft.url_env; delete draft.url; delete draft.secret_env; delete draft.secret; delete draft.public_base_url; delete draft.include_snapshot_base64; delete draft.headers;
        var tokenEnv = $id('chf-tg-token-env').value.trim();
        var token = $id('chf-tg-token').value.trim();
        if (tokenEnv) { draft.bot_token_env = tokenEnv; delete draft.bot_token_secret; } else if (token) { draft.bot_token_secret = token; delete draft.bot_token_env; } else { delete draft.bot_token_env; delete draft.bot_token_secret; }
        var chatEnv = $id('chf-tg-chat-env').value.trim();
        var chat = $id('chf-tg-chat').value.trim();
        if (chatEnv) { draft.chat_id_env = chatEnv; delete draft.chat_id; } else if (chat) {
          delete draft.chat_id_env;
          if (/^-?\d+$/.test(chat)) { draft.chat_id = Number(chat); } else { draft.chat_id = chat; }
        } else { delete draft.chat_id_env; delete draft.chat_id; }
      } else {
        delete draft.bot_token_env; delete draft.bot_token_secret; delete draft.chat_id_env; delete draft.chat_id;
        var urlEnv = $id('chf-wh-url-env').value.trim();
        var url = $id('chf-wh-url').value.trim();
        if (urlEnv) { draft.url_env = urlEnv; delete draft.url; } else if (url) { draft.url = url; delete draft.url_env; } else { delete draft.url_env; delete draft.url; }
        var secretEnv = $id('chf-wh-secret-env').value.trim();
        var secret = $id('chf-wh-secret').value.trim();
        if (secretEnv) { draft.secret_env = secretEnv; delete draft.secret; } else if (secret) { draft.secret = secret; delete draft.secret_env; } else { delete draft.secret_env; delete draft.secret; }
        var publicUrl = $id('chf-wh-public').value.trim();
        if (publicUrl) { draft.public_base_url = publicUrl; } else { delete draft.public_base_url; }
        draft.include_snapshot_base64 = $id('chf-wh-b64').checked;
        var headersText = $id('chf-wh-headers').value.trim();
        if (headersText) {
          try {
            var headers = JSON.parse(headersText);
            if (!headers || typeof headers !== 'object' || Array.isArray(headers)) { throw new Error('headers must be a JSON object'); }
            draft.headers = headers;
          } catch (err) {
            SS.toast('Custom headers: ' + err.message, true);
            return false;
          }
        } else { delete draft.headers; }
      }
      if (keepEditor) { return true; }
      return true;
    }

    async function loadOutbox() {
      var table = $id('ob-table');
      var summary = $id('ob-summary');
      if (!table) { return; }
      var filter = $id('ob-filter').value;
      try {
        var data = await SS.api('GET', '/api/alerts/outbox?limit=60' + (filter ? '&status=' + encodeURIComponent(filter) : ''));
        summary.textContent = 'Pending in outbox: ' + data.pending + ' • showing ' + data.alerts.length + ' recent deliveries';
        var html = '<table><thead><tr><th>Id</th><th>Created</th><th>Event</th><th>Channel</th><th>Purpose</th><th>Status</th><th>Attempts</th><th>Last error</th><th></th></tr></thead><tbody>';
        data.alerts.forEach(function (alert) {
          var removable = alert.status === 'failed_permanent' || alert.status === 'failed_retryable';
          html += '<tr><td>' + alert.id + '</td><td class="small nowrap">' + SS.esc(SS.fmtTime(alert.created_at_utc)) + '</td>' +
            '<td class="mono small">' + SS.esc(alert.event_id) + '</td><td>' + SS.esc(alert.channel_id) + '</td><td>' + SS.esc(alert.purpose) + '</td>' +
            '<td><span class="badge ' + (alert.status === 'sent' ? 'good' : alert.status === 'pending' ? 'info' : alert.status === 'failed_permanent' ? 'bad' : 'warn') + '">' + SS.esc(alert.status) + '</span></td>' +
            '<td>' + alert.attempts + '/' + alert.max_attempts + '</td><td class="small">' + SS.esc(alert.last_error || '') + '</td>' +
            '<td>' + (removable ? '<button type="button" class="btn small" data-ob-retry="' + alert.id + '">Retry</button>' : '') + '</td></tr>';
        });
        if (data.alerts.length === 0) { html += '<tr><td colspan="9" class="empty">No deliveries match this filter.</td></tr>'; }
        html += '</tbody></table>';
        table.innerHTML = html;
        table.querySelectorAll('[data-ob-retry]').forEach(function (button) {
          button.addEventListener('click', async function () {
            try {
              await SS.api('POST', '/api/alerts/' + button.dataset.obRetry + '/retry', {});
              SS.toast('Alert ' + button.dataset.obRetry + ' queued for retry');
              loadOutbox();
            } catch (err) { SS.toast(err.message, true); }
          });
        });
      } catch (err) {
        table.innerHTML = '<div class="form-error">' + SS.esc(err.message) + '</div>';
      }
    }
    render();
  }

  // ---------------------------------------------------------------------------
  // Advanced raw JSON draft editor
  // ---------------------------------------------------------------------------
  async function renderRawConfigPage(container) {
    var shell = await SS.configShell(container);
    var body = shell.body;
    body.innerHTML = '<div class="card"><h2>Advanced JSON</h2>' +
      '<p class="muted small">Edit the full draft configuration directly. Secrets shown as ***REDACTED*** are preserved from the stored configuration when you save or apply. Use “Validate” and “Apply changes” above.</p>' +
      '<textarea id="raw-json" class="mono" style="min-height:420px" spellcheck="false"></textarea>' +
      '<div class="btn-row" style="margin-top:10px">' +
      '<button type="button" class="btn small" id="raw-load">Load draft into editor</button>' +
      '<button type="button" class="btn primary small" id="raw-apply-text">Copy editor text into draft</button>' +
      '</div></div>';
    $id('raw-json').value = JSON.stringify(SS.state.draftDoc, null, 2);
    $id('raw-load').addEventListener('click', function () {
      $id('raw-json').value = JSON.stringify(SS.state.draftDoc, null, 2);
      SS.toast('Draft loaded into editor');
    });
    $id('raw-apply-text').addEventListener('click', function () {
      try {
        var parsed = JSON.parse($id('raw-json').value);
        if (!parsed || typeof parsed !== 'object' || Array.isArray(parsed)) { throw new Error('The configuration must be a JSON object'); }
        SS.pushConfigUndo();
        SS.state.draftDoc = parsed;
        SS.markDirty();
        SS.toast('Editor text copied into the draft — review with Validate, then Apply');
      } catch (err) {
        SS.toast('Invalid JSON: ' + err.message, true);
      }
    });
  }

  window.SSConfig = {
    renderZonesPage: renderZonesPage,
    renderConfigCameras: renderConfigCameras,
    renderSchedulesPage: renderSchedulesPage,
    renderChannelsPage: renderChannelsPage,
    renderRawConfigPage: renderRawConfigPage
  };
})();
