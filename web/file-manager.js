import { api } from './api.js';
import { localizeError, onLanguageChange, t } from './i18n.js';

export function installFileManager() {
  const dialog = document.getElementById('fileManager');
  const localList = document.getElementById('fmLocalList');
  const remoteList = document.getElementById('fmRemoteList');
  const remotePathInput = document.getElementById('fmRemotePath');
  const status = document.getElementById('fmStatus');
  const uploadQueue = document.getElementById('fmUploadQueue');
  const uploadQueueTitle = document.getElementById('fmUploadQueueTitle');
  const uploadQueueList = document.getElementById('fmUploadQueueList');
  if (!dialog || !localList || !remoteList) return;
  const supportsPopover = typeof uploadQueue.showPopover === 'function';
  if (!supportsPopover) uploadQueue.hidden = true;

  let localFiles = [];
  let localDirectory = null;
  let localStack = [];
  let remotePath = '';
  let remoteSelection = new Set();
  let remoteFiles = new Map();
  let localSelection = new Set();
  let transferInProgress = false;
  let queueHideTimer = 0;

  function queueIsVisible() {
    return supportsPopover ? uploadQueue.matches(':popover-open') : !uploadQueue.hidden;
  }
  function setQueueVisible(visible) {
    if (supportsPopover) {
      const open = uploadQueue.matches(':popover-open');
      if (visible && !open) uploadQueue.showPopover();
      else if (!visible && open) uploadQueue.hidePopover();
    } else {
      uploadQueue.hidden = !visible;
    }
  }

  const setStatus = (value = '') => { status.textContent = value; };
  const pathLabel = (path) => '/' + (path || '').split('/').filter(Boolean).join('/');

  function row(name, detail, type, checked, onToggle, onOpen) {
    const el = document.createElement('div');
    el.className = 'fmRow';
    const check = document.createElement('input');
    check.type = 'checkbox';
    check.checked = checked;
    check.disabled = type === 'directory';
    check.addEventListener('change', () => onToggle(check.checked));
    const icon = document.createElement('span');
    icon.className = 'fmIcon';
    icon.textContent = type === 'directory' ? '▰' : '◇';
    const label = document.createElement(type === 'directory' ? 'button' : 'span');
    label.className = 'fmName';
    label.textContent = name;
    if (type === 'directory') {
      label.type = 'button';
      label.addEventListener('click', onOpen);
    }
    const meta = document.createElement('small');
    meta.textContent = detail;
    el.append(check, icon, label, meta);
    return el;
  }

  function renderLocal() {
    const path = localStack.map((x) => x.name).join('/');
    document.getElementById('fmLocalPath').textContent = localDirectory ? `/${localDirectory.name}/${path}` : t('files.noFolder');
    localList.replaceChildren();
    if (localDirectory) {
      if (localStack.length) {
        const up = document.createElement('button');
        up.type = 'button'; up.className = 'fmParent'; up.textContent = '↰ ..';
        up.onclick = () => { localStack.pop(); localSelection.clear(); renderLocal(); };
        localList.append(up);
      }
      const current = localStack.length ? localStack[localStack.length - 1].handle : localDirectory;
      current.values().then(async (entries) => {
        const values = [];
        for await (const entry of entries) values.push(entry);
        values.sort((a, b) => Number(b.kind === 'directory') - Number(a.kind === 'directory') || a.name.localeCompare(b.name));
        for (const entry of values) {
          const id = [...localStack.map((x) => x.name), entry.name].join('/');
          if (entry.kind === 'directory') {
            localList.append(row(entry.name, t('files.folder'), entry.kind, false, () => {}, () => {
              localStack.push({ name: entry.name, handle: entry }); localSelection.clear(); renderLocal();
            }));
          } else {
            localList.append(row(entry.name, t('files.file'), entry.kind, localSelection.has(id), (selected) => {
              if (selected) localSelection.add(id); else localSelection.delete(id);
              updateButtons();
            }));
          }
        }
      }).catch(() => setStatus(t('files.localReadError')));
      return;
    }
    for (let i = 0; i < localFiles.length; i++) {
      const item = localFiles[i];
      localList.append(row(item.relativeName, formatSize(item.file.size), 'file', localSelection.has(String(i)), (selected) => {
        if (selected) localSelection.add(String(i)); else localSelection.delete(String(i));
        updateButtons();
      }));
    }
  }

  function formatSize(size) {
    if (!Number.isFinite(size)) return '';
    if (size < 1024) return `${size} B`;
    if (size < 1024 * 1024) return `${(size / 1024).toFixed(1)} KB`;
    return `${(size / (1024 * 1024)).toFixed(1)} MB`;
  }

  function formatRate(bytesPerSecond) {
    const rate = Math.max(0, Number(bytesPerSecond) || 0);
    if (rate < 1024) return `${rate.toFixed(0)} B/s`;
    if (rate < 1024 * 1024) return `${(rate / 1024).toFixed(1)} KB/s`;
    if (rate < 1024 * 1024 * 1024) return `${(rate / (1024 * 1024)).toFixed(1)} MB/s`;
    return `${(rate / (1024 * 1024 * 1024)).toFixed(1)} GB/s`;
  }

  async function refreshRemote() {
    remotePathInput.value = pathLabel(remotePath);
    remoteList.replaceChildren();
    remoteSelection.clear();
    remoteFiles.clear();
    updateButtons();
    try {
      const data = await api(`/api/files/remote-list?path=${encodeURIComponent(remotePath)}`);
      const entries = Array.isArray(data.entries) ? data.entries : [];
      entries.sort((a, b) => Number(b.type === 'directory') - Number(a.type === 'directory') || String(a.name).localeCompare(String(b.name)));
      for (const entry of entries) {
        const entryPath = remotePath ? `${remotePath}/${entry.name}` : entry.name;
        if (entry.type === 'file') remoteFiles.set(entryPath, { name: entry.name, size: Number(entry.size) || 0 });
        remoteList.append(row(entry.name, entry.type === 'directory' ? t('files.folder') : formatSize(entry.size), entry.type,
          remoteSelection.has(entryPath), (selected) => {
            if (selected) remoteSelection.add(entryPath); else remoteSelection.delete(entryPath);
            updateButtons();
          }, () => {
            remotePath = entryPath; refreshRemote();
          }));
      }
      if (!entries.length) remoteList.textContent = t('files.empty');
    } catch (error) {
      remoteList.textContent = error.detail || error.message || t('files.remoteReadError');
    }
  }

  function updateButtons() {
    document.getElementById('fmUpload').disabled = localSelection.size === 0 || transferInProgress;
    document.getElementById('fmDownload').disabled = remoteSelection.size === 0 || transferInProgress;
  }

  function makeTransferRow(nameText, size, state) {
    const row = document.createElement('div');
    row.className = 'fmTransferItem';
    row.dataset.state = 'queued';
    const top = document.createElement('div');
    top.className = 'fmTransferItemTop';
    const name = document.createElement('span');
    name.className = 'fmTransferItemName';
    name.textContent = nameText;
    name.title = nameText;
    const stateText = document.createElement('span');
    stateText.className = 'fmTransferItemMeta';
    stateText.textContent = state;
    const cancel = document.createElement('button');
    cancel.type = 'button';
    cancel.className = 'fmTransferCancel';
    cancel.textContent = '×';
    cancel.setAttribute('aria-label', t('files.cancelTransfer'));
    cancel.title = t('files.cancelTransfer');
    top.append(name, stateText, cancel);
    const track = document.createElement('div');
    track.className = 'fmTransferTrack';
    track.setAttribute('role', 'progressbar');
    track.setAttribute('aria-valuemin', '0');
    track.setAttribute('aria-valuemax', '100');
    track.setAttribute('aria-valuenow', '0');
    const fill = document.createElement('div');
    fill.className = 'fmTransferFill';
    track.append(fill);
    const meta = document.createElement('div');
    meta.className = 'fmTransferItemMeta';
    meta.textContent = `${t('files.uploadPercent', { percent: 0, done: formatSize(0), total: formatSize(size) })} · ${formatRate(0)}`;
    row.append(top, track, meta);
    uploadQueueList.append(row);
    const item = { row, fill, track, meta, stateText, cancel, size, state: 'queued', cancelled: false,
      lastSampleAt: performance.now(), lastSampleLoaded: 0, rateBps: 0, xhr: null };
    cancel.addEventListener('click', () => cancelTransfer(item));
    return item;
  }

  function cancelTransfer(item) {
    if (item.state === 'queued') {
      item.cancelled = true;
      item.cancel.disabled = true;
      updateTransferRow(item, 0, 'cancelled', t('files.transferCancelled'));
      return;
    }
    if (item.state !== 'uploading' && item.state !== 'downloading') return;
    item.cancelled = true;
    item.cancel.disabled = true;
    item.stateText.textContent = t('files.cancelling');
    if (item.xhr) item.xhr.abort();
  }

  function updateTransferRow(item, loaded, state, message) {
    item.state = state;
    const now = performance.now();
    const elapsed = (now - item.lastSampleAt) / 1000;
    if ((state === 'uploading' || state === 'downloading' || state === 'done') && elapsed >= 0.05) {
      const sample = Math.max(0, loaded - item.lastSampleLoaded) / elapsed;
      item.rateBps = item.lastSampleAt ? item.rateBps * 0.65 + sample * 0.35 : sample;
      item.lastSampleAt = now;
      item.lastSampleLoaded = loaded;
    }
    const percent = item.size > 0 ? Math.min(100, Math.round(loaded * 100 / item.size)) : (state === 'done' ? 100 : 0);
    item.row.dataset.state = state;
    item.fill.style.width = `${percent}%`;
    item.track.setAttribute('aria-valuenow', String(percent));
    item.stateText.textContent = message;
    item.cancel.disabled = state === 'done' || state === 'cancelled' || state === 'error' || state === 'saving';
    item.meta.textContent = `${t('files.uploadPercent', {
      percent,
      done: formatSize(Math.min(loaded, item.size)),
      total: formatSize(item.size),
    })} · ${formatRate(item.rateBps)}`;
  }

  function downloadWithProgress(url, size, onProgress, item) {
    return new Promise((resolve, reject) => {
      const xhr = new XMLHttpRequest();
      xhr.open('GET', url);
      xhr.responseType = 'blob';
      item.xhr = xhr;
      xhr.onprogress = (event) => onProgress(event.loaded, event.lengthComputable ? event.total : size);
      xhr.onload = async () => {
        item.xhr = null;
        if (xhr.status >= 200 && xhr.status < 300) {
          resolve(xhr.response);
          return;
        }
        let message = `${xhr.status}`;
        try {
          const data = JSON.parse(await xhr.response.text());
          if (data.error) message = localizeError(data.error, data.code, xhr.status);
        } catch {}
        const error = new Error(message);
        error.status = xhr.status;
        reject(error);
      };
      xhr.onerror = () => { item.xhr = null; reject(new Error(t('files.downloadFailed'))); };
      xhr.onabort = () => {
        item.xhr = null;
        const error = new Error(t('files.transferCancelled'));
        error.name = 'AbortError';
        reject(error);
      };
      xhr.send();
    });
  }

  async function saveDownload(blob, name, handle) {
    if (handle) {
      const writer = await handle.createWritable();
      await writer.write(blob);
      await writer.close();
      return;
    }
    const url = URL.createObjectURL(blob);
    const anchor = document.createElement('a');
    anchor.href = url;
    anchor.download = name;
    anchor.click();
    setTimeout(() => URL.revokeObjectURL(url), 30000);
  }

  function uploadWithProgress(url, file, onProgress, item) {
    return new Promise((resolve, reject) => {
      const xhr = new XMLHttpRequest();
      xhr.open('POST', url);
      item.xhr = xhr;
      xhr.upload.onprogress = (event) => {
        if (event.lengthComputable) onProgress(event.loaded, event.total);
      };
      xhr.onload = () => {
        item.xhr = null;
        let data = {};
        try { data = xhr.responseText ? JSON.parse(xhr.responseText) : {}; } catch {}
        if (xhr.status >= 200 && xhr.status < 300) resolve(data);
        else {
          const error = new Error(data.error ? localizeError(data.error, data.code, xhr.status) : `${xhr.status}`);
          error.status = xhr.status;
          reject(error);
        }
      };
      xhr.onerror = () => { item.xhr = null; reject(new Error(t('files.uploadFailed'))); };
      xhr.onabort = () => {
        item.xhr = null;
        const error = new Error(t('files.transferCancelled'));
        error.name = 'AbortError';
        reject(error);
      };
      xhr.send(file);
    });
  }

  async function selectedLocalFiles() {
    if (!localDirectory) return [...localSelection].map((index) => localFiles[Number(index)]).filter(Boolean);
    const result = [];
    for (const rel of localSelection) {
      const parts = rel.split('/');
      let dir = localDirectory;
      for (const part of parts.slice(0, -1)) dir = await dir.getDirectoryHandle(part);
      const handle = await dir.getFileHandle(parts.at(-1));
      const file = await handle.getFile();
      result.push({ file, relativeName: rel });
    }
    return result;
  }

  document.getElementById('filesButton')?.addEventListener('click', () => {
    const queueWasVisible = queueIsVisible();
    if (queueWasVisible) setQueueVisible(false);
    dialog.showModal();
    if (queueWasVisible) setQueueVisible(true);
    refreshRemote();
    renderLocal();
  });
  document.getElementById('fmClose').onclick = () => dialog.close();
  document.getElementById('fmPickLocal').onclick = () => {
    const picker = document.getElementById('fmFileInput');
    picker.webkitdirectory = false;
    picker.click();
  };
  document.getElementById('fmFileInput').addEventListener('change', (event) => {
    localDirectory = null; localStack = []; localSelection.clear();
    localFiles = [...event.target.files].map((file) => ({
      file,
      relativeName: file.webkitRelativePath || file.name,
    }));
    renderLocal(); updateButtons();
  });
  document.getElementById('fmPickFolder').onclick = async () => {
    if (!window.showDirectoryPicker) {
      setStatus(t('files.folderPickerUnsupported'));
      document.getElementById('fmFileInput').webkitdirectory = true;
      document.getElementById('fmFileInput').click();
      return;
    }
    try {
      localDirectory = await window.showDirectoryPicker({ mode: 'read' });
      localStack = []; localFiles = []; localSelection.clear();
      renderLocal(); updateButtons(); setStatus('');
    } catch (error) { if (error.name !== 'AbortError') setStatus(error.message); }
  };
  document.getElementById('fmRemoteUp').onclick = () => {
    remotePath = remotePath.split('/').slice(0, -1).join('/'); refreshRemote();
  };
  remotePathInput.addEventListener('keydown', (event) => {
    if (event.key !== 'Enter') return;
    event.preventDefault();
    remotePath = remotePathInput.value.trim().replace(/^\/+|\/+$/g, '');
    refreshRemote();
  });
  document.getElementById('fmRefresh').onclick = refreshRemote;
  document.getElementById('fmNewFolder').onclick = async () => {
    const name = prompt(t('files.folderName'));
    if (!name) return;
    try {
      await api('/api/files/remote-mkdir', 'POST', { path: remotePath, name });
      await refreshRemote();
    } catch (error) { setStatus(error.detail || error.message); }
  };
  document.getElementById('fmUpload').onclick = async () => {
    if (transferInProgress) return;
    transferInProgress = true;
    updateButtons();
    if (queueHideTimer) clearTimeout(queueHideTimer);
    let currentQueueItem = null;
    try {
      const files = await selectedLocalFiles();
      uploadQueueList.replaceChildren();
      uploadQueueTitle.textContent = t('files.transferQueueTitle', { count: files.length });
      setQueueVisible(files.length > 0);
      const queueItems = files.map((item) => makeTransferRow(item.relativeName, item.file.size, t('files.uploadQueued')));
      for (let index = 0; index < files.length; index++) {
        const item = files[index];
        const queueItem = queueItems[index];
        if (queueItem.cancelled) continue;
        currentQueueItem = queueItem;
        try {
          const parts = item.relativeName.split('/').filter(Boolean);
          let destination = remotePath;
          for (const folder of parts.slice(0, -1)) {
            if (queueItem.cancelled) break;
            try { await api('/api/files/remote-mkdir', 'POST', { path: destination, name: folder }); }
            catch (error) { if (error.status !== 400 && error.status !== 409) throw error; }
            destination = destination ? `${destination}/${folder}` : folder;
          }
          if (queueItem.cancelled) {
            updateTransferRow(queueItem, 0, 'cancelled', t('files.transferCancelled'));
            currentQueueItem = null;
            continue;
          }
          const file = item.file;
          const name = parts.at(-1) || file.name;
          setStatus(`${t('files.uploading')} ${name}`);
          updateTransferRow(queueItem, 0, 'uploading', t('files.uploading'));
          await uploadWithProgress(`/api/files/remote-upload?path=${encodeURIComponent(destination)}&name=${encodeURIComponent(name)}`, file,
            (loaded) => updateTransferRow(queueItem, loaded, 'uploading', t('files.uploading')), queueItem);
          if (queueItem.cancelled) throw Object.assign(new Error(t('files.transferCancelled')), { name: 'AbortError' });
          updateTransferRow(queueItem, file.size, 'done', t('files.uploadComplete'));
          currentQueueItem = null;
        } catch (error) {
          if (error.name === 'AbortError' || queueItem.cancelled) {
            updateTransferRow(queueItem, 0, 'cancelled', t('files.transferCancelled'));
            currentQueueItem = null;
            continue;
          }
          throw error;
        }
      }
      setStatus(queueItems.some((item) => item.state === 'done') ? t('files.uploadComplete') : t('files.transferCancelled'));
      await refreshRemote();
      queueHideTimer = setTimeout(() => setQueueVisible(false), 6000);
    } catch (error) {
      setStatus(error.message || t('files.uploadFailed'));
      if (currentQueueItem) {
        updateTransferRow(currentQueueItem, currentQueueItem.lastSampleLoaded, 'error', t('files.uploadFailed'));
      }
    } finally {
      transferInProgress = false;
      updateButtons();
    }
  };
  document.getElementById('fmDownload').onclick = async () => {
    if (!remoteSelection.size || transferInProgress) return;
    transferInProgress = true;
    updateButtons();
    if (queueHideTimer) clearTimeout(queueHideTimer);
    let currentQueueItem = null;
    try {
      const files = [...remoteSelection].map((path) => ({ path, ...remoteFiles.get(path) })).filter((file) => file.name);
      uploadQueueList.replaceChildren();
      uploadQueueTitle.textContent = t('files.transferQueueTitle', { count: files.length });
      setQueueVisible(files.length > 0);
      const queueItems = files.map((file) => makeTransferRow(file.name, file.size, t('files.uploadQueued')));
      const saveHandles = [];
      if (window.showSaveFilePicker) {
        for (const file of files) {
          saveHandles.push(await window.showSaveFilePicker({ suggestedName: file.name }));
        }
      }
      for (let index = 0; index < files.length; index++) {
        const file = files[index];
        const queueItem = queueItems[index];
        if (queueItem.cancelled) continue;
        currentQueueItem = queueItem;
        try {
          setStatus(`${t('files.downloading')} ${file.name}`);
          updateTransferRow(queueItem, 0, 'downloading', t('files.downloading'));
          const blob = await downloadWithProgress(
            `/api/files/remote-download?path=${encodeURIComponent(file.path)}`,
            file.size,
            (loaded, total) => {
              queueItem.size = total || file.size;
              updateTransferRow(queueItem, loaded, 'downloading', t('files.downloading'));
            },
            queueItem,
          );
          if (queueItem.cancelled) throw Object.assign(new Error(t('files.transferCancelled')), { name: 'AbortError' });
          updateTransferRow(queueItem, queueItem.size, 'saving', t('files.downloadSaving'));
          await saveDownload(blob, file.name, saveHandles[index]);
          updateTransferRow(queueItem, file.size, 'done', t('files.downloadComplete'));
          currentQueueItem = null;
        } catch (error) {
          if (error.name === 'AbortError' || queueItem.cancelled) {
            updateTransferRow(queueItem, queueItem.lastSampleLoaded, 'cancelled', t('files.transferCancelled'));
            currentQueueItem = null;
            continue;
          }
          throw error;
        }
      }
      setStatus(t('files.downloadComplete'));
      queueHideTimer = setTimeout(() => setQueueVisible(false), 6000);
    } catch (error) {
      if (error.name !== 'AbortError') setStatus(error.message || t('files.downloadFailed'));
      if (currentQueueItem) {
        updateTransferRow(currentQueueItem, currentQueueItem.lastSampleLoaded, 'error', t('files.downloadFailed'));
      }
    } finally {
      transferInProgress = false;
      updateButtons();
    }
  };
  onLanguageChange(() => {
    renderLocal();
    if (dialog.open) refreshRemote();
    const count = uploadQueueList.children.length;
    if (count) uploadQueueTitle.textContent = t('files.transferQueueTitle', { count });
  });
  renderLocal();
}
