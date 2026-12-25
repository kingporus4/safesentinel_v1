/* Safe Sentinel desktop bridge.
   Exposes a small, dependency-free API for the native shells (Windows
   WebView2 and Linux WebKitGTK). Outside a desktop shell every call is a
   harmless no-op, so the web UI keeps working in a normal browser. */
(function () {
  'use strict';

  var MAX_EVENT_ID = 192;
  var MAX_TITLE = 200;
  var MAX_CAMERA = 200;
  var MAX_SEVERITY = 40;

  function webview2() {
    if (window.chrome && window.chrome.webview &&
        typeof window.chrome.webview.postMessage === 'function') {
      return window.chrome.webview;
    }
    return null;
  }

  function webkitShell() {
    if (window.webkit && window.webkit.messageHandlers &&
        window.webkit.messageHandlers.safeSentinel &&
        typeof window.webkit.messageHandlers.safeSentinel.postMessage === 'function') {
      return window.webkit.messageHandlers.safeSentinel;
    }
    return null;
  }

  function asText(value, fallback, maxLength) {
    var text = value === undefined || value === null ? '' : String(value);
    if (!text && fallback !== undefined) { text = fallback; }
    return text.slice(0, maxLength);
  }

  function post(message) {
    var host = webview2();
    if (host) {
      try { host.postMessage(message); return true; } catch (err) { return false; }
    }
    host = webkitShell();
    if (host) {
      try { host.postMessage(JSON.stringify(message)); return true; } catch (err) { return false; }
    }
    return false;
  }

  function notifyAlert(alert) {
    if (!alert || typeof alert !== 'object') { return false; }
    var eventId = asText(alert.event_id, '', MAX_EVENT_ID);
    if (!eventId) { return false; }
    return post({
      type: 'notify',
      event_id: eventId,
      title: asText(alert.title, 'New alert', MAX_TITLE),
      camera: asText(alert.camera_name || alert.subtitle, '', MAX_CAMERA),
      severity: asText(alert.severity, 'alert', MAX_SEVERITY)
    });
  }

  // --- Native window chrome (Windows WebView2 shell) ------------------------
  var controlsSupported = webview2() !== null;
  var SHIELD_SVG = '<svg viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
    '<path d="M12 3 5 6v5.2c0 4.3 2.9 7.5 7 9.8 4.1-2.3 7-5.5 7-9.8V6l-7-3Z" fill="currentColor" opacity=".15"/>' +
    '<path d="M12 3 5 6v5.2c0 4.3 2.9 7.5 7 9.8 4.1-2.3 7-5.5 7-9.8V6l-7-3Z" stroke="currentColor" stroke-width="1.8" stroke-linejoin="round"/>' +
    '</svg>';

  function windowControl(action) {
    if (action === 'minimize' || action === 'toggle-maximize' || action === 'close') {
      return post({ type: 'window-control', action: action });
    }
    return false;
  }

  function applyWindowState(maximized) {
    var btn = document.querySelector('#ss-titlebar [data-win="maximize"]');
    if (!btn) { return; }
    var isMaximized = !!maximized;
    btn.classList.toggle('is-maximized', isMaximized);
    var label = isMaximized ? 'Restore' : 'Maximize';
    btn.setAttribute('aria-label', label);
    btn.setAttribute('title', label);
  }

  function initTitlebar() {
    if (!controlsSupported || !document.body || document.getElementById('ss-titlebar')) { return; }
    var bar = document.createElement('div');
    bar.id = 'ss-titlebar';
    bar.className = 'ss-titlebar';
    bar.innerHTML =
      '<div class="ss-titlebar-brand" aria-hidden="true">' + SHIELD_SVG + '<span>Safe Sentinel</span></div>' +
      '<div class="ss-titlebar-drag" aria-hidden="true"></div>' +
      '<div class="ss-titlebar-controls">' +
        '<button type="button" class="ss-win-btn" data-win="minimize" aria-label="Minimize" title="Minimize">' +
          '<svg viewBox="0 0 10 10" shape-rendering="crispEdges"><path d="M0.5 5.5h9" stroke="currentColor" fill="none"/></svg>' +
        '</button>' +
        '<button type="button" class="ss-win-btn" data-win="maximize" aria-label="Maximize" title="Maximize">' +
          '<svg class="icon-max" viewBox="0 0 10 10" shape-rendering="crispEdges"><rect x="0.5" y="0.5" width="9" height="9" stroke="currentColor" fill="none"/></svg>' +
          '<svg class="icon-restore" viewBox="0 0 10 10" shape-rendering="crispEdges"><rect x="0.5" y="2.5" width="7" height="7" stroke="currentColor" fill="none"/><path d="M2.5 2.5V0.5h7v7h-2" stroke="currentColor" fill="none"/></svg>' +
        '</button>' +
        '<button type="button" class="ss-win-btn ss-win-close" data-win="close" aria-label="Close" title="Close">' +
          '<svg viewBox="0 0 10 10" shape-rendering="crispEdges"><path d="M0.5 0.5l9 9M9.5 0.5l-9 9" stroke="currentColor" fill="none"/></svg>' +
        '</button>' +
      '</div>';
    document.body.insertBefore(bar, document.body.firstChild);
    document.documentElement.classList.add('ss-desktop-window');

    bar.addEventListener('click', function (event) {
      var btn = event.target && event.target.closest ? event.target.closest('[data-win]') : null;
      if (!btn) { return; }
      var action = btn.getAttribute('data-win');
      if (action === 'minimize') { windowControl('minimize'); }
      else if (action === 'maximize') { windowControl('toggle-maximize'); }
      else if (action === 'close') { windowControl('close'); }
    });

    var lastDown = 0;
    bar.addEventListener('mousedown', function (event) {
      if (event.button !== 0) { return; }
      var target = event.target;
      if (target && target.closest && target.closest('.ss-titlebar-controls')) { return; }
      event.preventDefault();
      var now = Date.now();
      if (now - lastDown < 400) {
        lastDown = 0;
        windowControl('toggle-maximize');
        return;
      }
      lastDown = now;
      post({ type: 'window-drag' });
    });
  }

  function initHostMessages() {
    var host = webview2();
    if (!host || typeof host.addEventListener !== 'function') { return; }
    host.addEventListener('message', function (event) {
      var data = event && event.data;
      if (typeof data === 'string') {
        try { data = JSON.parse(data); } catch (err) { return; }
      }
      if (data && typeof data === 'object' && data.type === 'window-state') {
        applyWindowState(data.maximized);
      }
    });
  }

  function init() {
    initHostMessages();
    initTitlebar();
  }

  window.SafeSentinelDesktop = {
    available: webview2() !== null || webkitShell() !== null,
    controls: controlsSupported,
    notifyAlert: notifyAlert,
    windowControl: windowControl,
    _applyWindowState: applyWindowState
  };

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
