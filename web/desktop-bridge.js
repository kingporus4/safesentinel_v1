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

  window.SafeSentinelDesktop = {
    available: webview2() !== null || webkitShell() !== null,
    notifyAlert: notifyAlert
  };
})();
