// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
// The file server's page: the card's folders in the app's look, over the Pi's small JSON interface
// (rmfileserver.cpp): /api/info, /api/list, /api/state, /api/op, /api/up, /get/. Drag and drop of files and folders
// (sent one at a time, each with its progress), the file and folder pickers, rename, move, delete, previews, PLAY ON
// THE PI, a live list, the PIN shown on the TV, TRANSFERS and ABOUT.
'use strict';

const $ = (id) => document.getElementById(id);
function h(tag, props, ...kids) {
	const e = document.createElement(tag);
	for (const [k, v] of Object.entries(props || {})) {
		if (k === 'class') e.className = v; else if (k === 'text') e.textContent = v;
		else if (k.startsWith('on')) e.addEventListener(k.slice(2), v); else e.setAttribute(k, v);
	}
	for (const k of kids) if (k != null) e.append(k);
	return e;
}
function size(n) {
	if (n >= 1 << 30) return (n / (1 << 30)).toFixed(1) + ' GB';
	if (n >= 1 << 20) return (Math.floor(n / (1 << 20) * 10) / 10).toFixed(1) + ' MB';
	return Math.ceil(n / 1024) + ' KB';
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const join = (dir, name) => !name ? dir : dir ? dir + '/' + name : name;
const ext = (name) => { const i = name.lastIndexOf('.'); return i > 0 ? name.slice(i + 1).toLowerCase() : ''; };
// a card path in a URL, each part encoded ('+' too: the Pi reads it as a space); and the folder in the page's address
const urlPath = (p) => p.split('/').map(encodeURIComponent).join('/');
const fileUrl = (p, view) => '/get/' + urlPath(p) + '?' + new URLSearchParams(Object.assign(view ? { view: 1 } : {}, { pin: S.pin }));
const hashOf = (dir) => '#/' + urlPath(dir);
const dirOfHash = (hash) => hash.slice(2).split('/').map((x) => { try { return decodeURIComponent(x); } catch (e) { return x; } }).join('/');

// The device's font crisp at any scale (the screen's, the browser's zoom): a Terminus pixel must be a whole number of
// device pixels, so each of the three text sizes (16, 24, 32 page pixels) takes the Terminus height, or a whole multiple
// of one, closest to it on this screen (at 125 %: the 20-pixel Terminus for 16 page pixels). ?font=fixed: as drawn
const TERMINUS = [32, 28, 24, 22, 20, 18, 16, 14];		// the largest first: on a tie, the more detailed
function fitFonts() {
	if (/[?&]font=fixed/.test(location.search)) return;
	const ratio = window.devicePixelRatio || 1, root = document.documentElement.style;
	for (const [role, want] of [['s', 16], ['m', 24], ['l', 32]]) {
		let best = null;
		for (const h of TERMINUS) for (let k = 1; k <= 4; k++) {
			const miss = Math.abs(h * k - want * ratio) + (k > 1 ? 3 : 0);	// a doubled font only when much closer
			if (!best || miss < best.miss) best = { miss, h, k };
		}
		root.setProperty('--' + role, (best.h * best.k / ratio) + 'px');
		root.setProperty('--f' + role, `T${best.h},ui-monospace,monospace`);
	}
}
fitFonts();
let fitRatio = window.devicePixelRatio;
window.addEventListener('resize', () => { if (window.devicePixelRatio !== fitRatio) { fitRatio = window.devicePixelRatio; fitFonts(); } });

// What a file is, by its extension: the list's kind and the status line's words
const KINDS = {
	nex: ['NEX', 'NEX program'], nxs: ['STATE', 'MetalNext state'], img: ['IMAGE', 'card image'],
	sna: ['SNA', 'snapshot'], z80: ['Z80', 'snapshot'], tap: ['TAP', 'tape'], tzx: ['TZX', 'tape'],
	scr: ['SCR', 'Spectrum screen'], sms: ['SMS', 'Master System game'], gg: ['GG', 'Game Gear game'],
	md: ['MD', 'Mega Drive game'], gen: ['GEN', 'Mega Drive game'], smd: ['SMD', 'Mega Drive game'],
	pce: ['PCE', 'PC Engine game'], p8: ['P8', 'PICO-8 cart'], sav: ['SAV', 'battery save'],
	png: ['PNG', 'picture'], bmp: ['BMP', 'picture'], jpg: ['JPG', 'picture'], jpeg: ['JPG', 'picture'],
	gif: ['GIF', 'picture'], webp: ['WEBP', 'picture'], txt: ['TEXT', 'text'], cfg: ['CFG', 'settings'],
	ini: ['INI', 'settings'], conf: ['CONF', 'settings'], log: ['LOG', 'log'], csv: ['CSV', 'table'],
	xml: ['XML', 'text'], json: ['JSON', 'text'], zip: ['ZIP', 'archive'], bin: ['BIN', 'binary'],
	esp: ['STATE', 'ESPectrum state']
};
for (let i = 0; i < 10; i++) KINDS['st' + i] = ['STATE', 'save state'];
const PICTURES = new Set(['png', 'bmp', 'jpg', 'jpeg', 'gif', 'webp']);
const TEXTS = new Set(['txt', 'cfg', 'ini', 'conf', 'log', 'csv', 'xml', 'json', 'p8', 'nfo']);
const STATES = new Set(['nxs', 'esp', 'sav', 'st0', 'st1', 'st2', 'st3', 'st4', 'st5', 'st6', 'st7', 'st8', 'st9']);

const S = {
	info: null, pin: '', dir: '', items: [], view: [], sel: new Set(), cur: -1, anchor: -1,
	sort: 'name', sig: '', changes: -1, section: 'files', xfers: [], running: false, cancel: false,
	dialog: false, typed: '', typedAt: 0, plain: false
};
const SORTS = ['name', 'date', 'size', 'kind'];

// ---- the Pi's interface
const PIN_KEY = 'rm-pin-' + location.host;
async function api(path, params, form) {
	for (;;) {
		let r;
		try {
			if (form) {
				const body = new URLSearchParams(Object.assign({}, form, { pin: S.pin }));
				r = await fetch(path, { method: 'POST', body });
			} else {
				r = await fetch(path + '?' + new URLSearchParams(Object.assign({}, params, { pin: S.pin })));
			}
		} catch (e) {
			return { ok: 0, msg: 'The Pi did not answer (is its file server still on?).' };
		}
		let j;
		try { j = await r.json(); } catch (e) { return { ok: 0, msg: 'The Pi answered ' + r.status + '.' }; }
		if (!j.pin) return j;
		if (!(await askPin(j))) return { ok: 0, msg: 'No PIN.' };
	}
}

async function askPin(j) {
	if (j.pin === 'pause') {
		await dialog({ title: 'PIN', lines: [['Too many wrong PINs.', 'q'], ['Wait ' + j.s + ' s, then try again.', 'd']], buttons: ['OK'] });
		await sleep(1000 * (j.s || 5));
	}
	const r = await dialog({
		title: 'PIN', lines: [[j.pin === 'wrong' ? 'That PIN is not the one on the TV.' : 'Type the PIN shown on the TV.', j.pin === 'wrong' ? 'q' : ''],
			['It is on the file server\'s screen, beside the address.', 'd']],
		input: { value: '', mode: 'numeric', max: 8 }, buttons: ['OK', 'CANCEL'], cancel: 1
	});
	if (r.button !== 0) return false;
	S.pin = r.value.trim();
	try { localStorage.setItem(PIN_KEY, S.pin); } catch (e) { /* private window */ }
	return true;
}

// ---- dialogs, as the apps' KEEP dialog: a title band, lines, maybe a field or a body, buttons (Left, Right, Enter, Esc)
function dialog(o) {
	return new Promise((resolve) => {
		S.dialog = true;
		$('dtitle').textContent = o.title;
		const body = $('dbody');
		body.replaceChildren();
		for (const [t, c] of o.lines || []) body.append(h('p', { class: c || '', text: t }));
		if (o.node) body.append(o.node);
		let input = null;
		if (o.input) {
			input = h('input', { type: 'text', spellcheck: 'false', autocomplete: 'off' });
			if (o.input.mode) input.setAttribute('inputmode', o.input.mode);
			if (o.input.max) input.maxLength = o.input.max;
			input.value = o.input.value;
			body.append(input);
		}
		const btns = $('dbtns');
		btns.replaceChildren();
		let on = o.def || 0;
		const buttons = o.buttons.map((t, i) => h('button', { text: t, onclick: () => done(i) }));
		const mark = () => buttons.forEach((b, i) => b.classList.toggle('on', i === on));
		btns.append(...buttons);
		mark();
		const veil = $('veil');
		veil.classList.add('on');
		function key(e) {
			if (e.key === 'Escape') { e.preventDefault(); done(o.cancel != null ? o.cancel : buttons.length - 1); }
			else if (e.key === 'Enter') { e.preventDefault(); done(on); }
			else if ((e.key === 'ArrowRight' || e.key === 'ArrowLeft') && document.activeElement !== input) {
				e.preventDefault();
				on = (on + (e.key === 'ArrowRight' ? 1 : buttons.length - 1)) % buttons.length;
				mark();
			}
			e.stopPropagation();
		}
		function done(i) {
			document.removeEventListener('keydown', key, true);
			veil.classList.remove('on');
			S.dialog = false;
			if (o.onclose) o.onclose();
			resolve({ button: i, value: input ? input.value : '' });
		}
		document.addEventListener('keydown', key, true);
		if (input) {
			input.focus();
			if (o.input.select) input.setSelectionRange(0, o.input.select);
			else input.select();
		} else buttons[on].focus();
	});
}
const say = (title, text, cls) => dialog({ title, lines: [[text, cls || 'q']], buttons: ['OK'] });

// ---- the header: the app's name and decoration (its rmlook_deco_t: two fifths of the band each stripe)
function drawHeader() {
	const I = S.info;
	$('app').textContent = I.name;
	document.title = I.title;
	const svg = $('deco'), hgt = 56, w = hgt * 2 / 5, c = I.deco.c || [];
	let width = 0, inner = '';
	if (I.deco.style === 'slanted') {
		width = c.length * w + hgt;
		inner = c.map((col, i) => `<polygon fill="${col}" points="${i * w},${hgt} ${(i + 1) * w},${hgt} ${(i + 1) * w + hgt},0 ${i * w + hgt},0"/>`).join('');
	} else if (I.deco.style === 'vertical') {
		width = c.length * w;
		inner = c.map((col, i) => `<rect fill="${col}" x="${i * w}" y="0" width="${w}" height="${hgt}"/>`).join('');
	} else if (I.deco.style === 'chips') {
		const q = hgt / 2, gap = q / 4;
		width = c.length * (q + gap);
		inner = c.map((col, i) => `<rect fill="${col}" x="${i * (q + gap)}" y="${q / 2}" width="${q}" height="${q}"/>`).join('');
	}
	if (I.deco.style === 'icon') {		// a picture of the app's own (the launcher's), served as /icon.png
		width = 46;
		inner = '<image href="/icon.png" x="0" y="6" width="46" height="44"/>';
	}
	svg.setAttribute('viewBox', `0 0 ${width || 1} ${hgt}`);
	svg.style.width = width + 'px';
	svg.innerHTML = inner;
	$('board').textContent = I.board || '';
}

// ---- the list
function kindOf(it) {
	if (it.up) return ['UP', 'the folder above', 'folder'];
	if (it.d) return ['FOLDER', 'folder', 'folder'];
	if (it.p) return ['BOOT', it.p === 1 ? 'the Pi\'s firmware: never changed from here' : 'a boot file: never changed from here', 'lock'];
	const e = ext(it.n), k = KINDS[e];
	return [k ? k[0] : (e ? e.toUpperCase().slice(0, 5) : 'FILE'), k ? k[1] : 'file', STATES.has(e) ? 'state' : ''];
}
const playable = (it) => !it.d && !it.up && (S.info.play || []).includes('.' + ext(it.n));
const locked = (it) => it.up || it.p || (S.dir === '' && it.d && /^(overlays|firmware)$/i.test(it.n));

function sortItems() {
	const cmp = {
		name: (a, b) => a.n.localeCompare(b.n, undefined, { sensitivity: 'base', numeric: true }),
		date: (a, b) => (b.t || '').localeCompare(a.t || ''),
		size: (a, b) => b.s - a.s,
		kind: (a, b) => kindOf(a)[0].localeCompare(kindOf(b)[0])
	}[S.sort];
	const v = S.items.slice().sort((a, b) => (b.d - a.d) || cmp(a, b) || a.n.localeCompare(b.n));
	S.view = S.dir ? [{ n: '..', up: 1, d: 1, s: 0 }].concat(v) : v;
	$('sort').textContent = 'BY ' + S.sort.toUpperCase();
}

function drawList() {
	const tbody = h('tbody');
	S.view.forEach((it, i) => {
		const [k, , cls] = kindOf(it);
		const sel = S.sel.has(it.n) && !it.up;
		const tr = h('tr', { class: (sel ? 'sel' : '') + (i === S.cur ? ' cur' : ''), 'data-i': i },
			h('td', { class: 'c' }, it.up ? null : h('span', { class: 'box' })),
			h('td', { class: 'n ' + cls, text: it.up ? '..' : it.n + (it.d ? '/' : '') }),
			h('td', { class: 'k', text: k }),
			h('td', { class: 'x', text: it.isNew ? 'NEW' : (locked(it) && !it.up ? 'LOCKED' : '') }),
			h('td', { class: 's', text: it.d ? '' : size(it.s) }),
			h('td', { class: 'd', text: it.up ? '' : (it.t || '') }));
		if (!locked(it)) tr.draggable = true;
		tbody.append(tr);
	});
	$('list').replaceChildren(tbody);
	$('empty').textContent = S.items.length ? '' : 'This folder is empty. Drop files or folders here.';
	const folders = S.items.filter((i) => i.d).length, files = S.items.length - folders;
	$('count').textContent = `${folders ? folders + (folders === 1 ? ' folder' : ' folders') : ''}${folders && files ? ', ' : ''}${files ? files + (files === 1 ? ' file' : ' files') : ''}` || 'empty';
	drawCrumbs();
	drawStatus();
}

// the selection shown on the rows drawn (not drawn again: a double click needs the same row under both clicks)
function markSel() {
	const rows = $('list').rows;
	S.view.forEach((it, i) => {
		const tr = rows[i];
		if (!tr) return;
		tr.classList.toggle('sel', S.sel.has(it.n) && !it.up);
		tr.classList.toggle('cur', i === S.cur);
	});
	drawStatus();
}

function drawCrumbs() {
	const c = $('crumbs');
	c.replaceChildren(h('a', { href: '#/', 'data-path': '', text: 'SD:' }), '/');
	let acc = '';
	for (const part of S.dir ? S.dir.split('/') : []) {
		acc = join(acc, part);
		c.append(h('a', { href: hashOf(acc), 'data-path': acc, text: part }), '/');
	}
}

function selected() { return S.items.filter((it) => S.sel.has(it.n)); }
function drawStatus() {
	const sel = selected(), one = sel.length === 1 ? sel[0] : null;
	if (one) {
		const [, words] = kindOf(one);
		$('stl').textContent = 'SD:/' + join(S.dir, one.n) + (one.d ? '/' : '');
		$('str').textContent = words + (one.d ? '' : ', ' + size(one.s)) + (playable(one) ? ': PLAY starts it' : '');
	} else if (sel.length) {
		$('stl').textContent = sel.length + ' selected';
		$('str').textContent = size(sel.reduce((a, it) => a + (it.d ? 0 : it.s), 0)) + (sel.some((i) => i.d) ? ' and folders' : '');
	} else {
		$('stl').textContent = 'SD:/' + (S.dir ? S.dir + '/' : '');
		$('str').textContent = size(S.items.reduce((a, it) => a + (it.d ? 0 : it.s), 0)) + ' in files here';
	}
	const free = sel.filter((it) => !locked(it));
	const btn = (a) => document.querySelector(`#bar [data-a="${a}"]`);
	btn('download').disabled = !sel.length || sel.some((it) => it.d && !S.info.zip);
	btn('play').disabled = !(one && playable(one));
	btn('rename').disabled = !(one && !locked(one));
	btn('move').disabled = !free.length || free.length !== sel.length;
	btn('delete').disabled = !free.length || free.length !== sel.length;
	$('b-play').hidden = !(S.info.play && S.info.play.length);
}

function drawFree(j) {
	if (j.total) {
		$('free').textContent = size(j.free) + ' free of ' + size(j.total);
		$('meter').style.width = Math.round(100 * j.free / j.total) + '%';
	}
}

async function load(dir, keep) {
	const j = await api('/api/list', { dir });
	if (!j.ok) {
		if (dir !== '') { await say('FOLDER', j.msg || 'That folder can\'t be read.'); return load('', false); }
		$('empty').textContent = j.msg || 'The card can\'t be read.';
		return;
	}
	const changed = dir !== S.dir;
	const fresh = keep ? new Set(S.items.filter((i) => i.isNew).map((i) => i.n)) : new Set();
	S.dir = j.dir;
	S.items = j.items;
	for (const it of S.items) if (fresh.has(it.n) || (S.justSent && S.justSent.has(join(S.dir, it.n)))) it.isNew = 1;
	S.sig = j.sig;
	if (changed || !keep) { S.sel.clear(); S.cur = -1; S.anchor = -1; }
	else for (const n of [...S.sel]) if (!S.items.some((i) => i.n === n)) S.sel.delete(n);
	sortItems();
	drawList();
	drawFree(j);
	const want = hashOf(S.dir);
	if (location.hash !== want) history.replaceState(null, '', want);
}

// ---- choosing rows: click, Ctrl and Shift, the box; double click opens; on a phone a tap on a folder opens it
const phone = () => matchMedia('(max-width:700px)').matches;
function rowOf(e) { const tr = e.target.closest('tr'); return tr ? +tr.dataset.i : -1; }
$('list').addEventListener('click', (e) => {
	const i = rowOf(e);
	if (i < 0) return;
	const it = S.view[i];
	if (it.up) { open(it); return; }
	if (phone() && it.d && !e.target.closest('.c')) { open(it); return; }
	if (e.shiftKey && S.anchor >= 0) {
		S.sel.clear();
		const [a, b] = [Math.min(S.anchor, i), Math.max(S.anchor, i)];
		for (let k = a; k <= b; k++) if (!S.view[k].up) S.sel.add(S.view[k].n);
	} else if (e.ctrlKey || e.metaKey || e.target.closest('.c')) {
		S.sel.has(it.n) ? S.sel.delete(it.n) : S.sel.add(it.n);
		S.anchor = i;
	} else {
		S.sel.clear(); S.sel.add(it.n); S.anchor = i;
	}
	S.cur = i;
	markSel();
});
$('list').addEventListener('dblclick', (e) => { const i = rowOf(e); if (i >= 0) open(S.view[i]); });

function open(it) {
	if (it.up) return load(S.dir.includes('/') ? S.dir.slice(0, S.dir.lastIndexOf('/')) : '');
	if (it.d) return load(join(S.dir, it.n));
	const e = ext(it.n);
	if (PICTURES.has(e) || TEXTS.has(e) || (e === 'scr' && it.s === 6912)) return preview(it);
	download([it]);
}

$('crumbs').addEventListener('click', (e) => {
	const a = e.target.closest('a');
	if (!a) return;
	e.preventDefault();
	load(a.dataset.path);
});
$('sort').addEventListener('click', (e) => {
	e.preventDefault();
	S.sort = SORTS[(SORTS.indexOf(S.sort) + 1) % SORTS.length];
	sortItems(); drawList();
});

// the keys: arrows, Enter, Backspace, Delete, F2, Ctrl+A, Esc, letters jump to a name
document.addEventListener('keydown', (e) => {
	if (S.dialog || S.section !== 'files' || e.target.tagName === 'INPUT') return;
	const n = S.view.length;
	const move = (to, plain) => {
		to = Math.max(0, Math.min(n - 1, to));
		const extend = e.shiftKey && !plain;
		S.cur = to;
		if (!extend || S.anchor < 0) { S.sel.clear(); S.anchor = to; }
		if (extend) {
			S.sel.clear();
			for (let k = Math.min(S.anchor, to); k <= Math.max(S.anchor, to); k++) if (!S.view[k].up) S.sel.add(S.view[k].n);
		} else if (!S.view[to].up) S.sel.add(S.view[to].n);
		markSel();
		const tr = $('list').rows[to];
		if (tr) tr.scrollIntoView({ block: 'nearest' });
	};
	if (e.key === 'ArrowDown') { e.preventDefault(); move(S.cur + 1); }
	else if (e.key === 'ArrowUp') { e.preventDefault(); move(S.cur < 0 ? 0 : S.cur - 1); }
	else if (e.key === 'Home') { e.preventDefault(); move(0); }
	else if (e.key === 'End') { e.preventDefault(); move(n - 1); }
	else if (e.key === 'PageDown') { e.preventDefault(); move(S.cur + 15); }
	else if (e.key === 'PageUp') { e.preventDefault(); move(S.cur - 15); }
	else if (e.key === 'Enter' && S.cur >= 0) { e.preventDefault(); open(S.view[S.cur]); }
	else if (e.key === 'Backspace' && S.dir) { e.preventDefault(); open({ up: 1 }); }
	else if (e.key === 'Delete') { e.preventDefault(); act('delete'); }
	else if (e.key === 'F2') { e.preventDefault(); act('rename'); }
	else if (e.key === 'Escape') { S.sel.clear(); markSel(); }
	else if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'a') {
		e.preventDefault(); S.items.forEach((i) => S.sel.add(i.n)); markSel();
	} else if (e.key.length === 1 && !e.ctrlKey && !e.metaKey && !e.altKey) {
		const now = Date.now();
		S.typed = (now - S.typedAt < 900 ? S.typed : '') + e.key.toLowerCase();
		S.typedAt = now;
		const k = S.view.findIndex((it) => !it.up && it.n.toLowerCase().startsWith(S.typed));
		if (k >= 0) move(k, true);
	}
});

// ---- the actions
document.getElementById('bar').addEventListener('click', (e) => {
	const b = e.target.closest('button');
	if (b && !b.disabled) act(b.dataset.a);
});
async function act(a) {
	const sel = selected();
	if (a === 'more') {			// a phone's bar: the actions it has no room for
		const all = [['mkdir', 'NEW FOLDER'], ['upfolder', 'UPLOAD FOLDER'], ['rename', 'RENAME'], ['move', 'MOVE']];
		const opts = all.filter(([k]) => !document.querySelector(`#bar [data-a="${k}"]`).disabled);
		const r = await dialog({ title: 'MORE', lines: [], buttons: opts.map((o) => o[1]).concat(['CANCEL']), cancel: opts.length });
		if (r.button < opts.length) act(opts[r.button][0]);
		return;
	}
	if (a === 'upload') return $('pick').click();
	if (a === 'upfolder') return $('pickdir').click();
	if (a === 'mkdir') {
		const r = await dialog({ title: 'NEW FOLDER', lines: [['In SD:/' + (S.dir ? S.dir + '/' : ''), 'd']], input: { value: '' }, buttons: ['MAKE IT', 'CANCEL'], cancel: 1 });
		if (r.button !== 0 || !r.value.trim()) return;
		const j = await api('/api/op', null, { op: 'mkdir', dir: S.dir, name: r.value.trim() });
		if (!j.ok) return say('NEW FOLDER', j.msg);
		await load(S.dir, true);
		S.sel = new Set([r.value.trim()]); drawList();
		return;
	}
	if (a === 'download') return download(sel);
	if (a === 'play') {
		const it = sel[0];
		const j = await api('/api/op', null, { op: 'play', dir: S.dir, name: it.n });
		return say('PLAY ON THE PI', j.ok ? it.n + ' started on the Pi.' : j.msg, j.ok ? '' : 'q');
	}
	if (a === 'rename') {
		const it = sel[0];
		if (!it || locked(it)) return;
		const dot = it.d ? -1 : it.n.lastIndexOf('.');
		const r = await dialog({ title: 'RENAME', lines: [['SD:/' + join(S.dir, it.n), 'd']], input: { value: it.n, select: dot > 0 ? dot : it.n.length }, buttons: ['RENAME', 'CANCEL'], cancel: 1 });
		const to = r.value.trim();
		if (r.button !== 0 || !to || to === it.n) return;
		const j = await api('/api/op', null, { op: 'rename', dir: S.dir, name: it.n, to });
		if (!j.ok) return say('RENAME', j.msg);
		await load(S.dir, true);
		S.sel = new Set([to]); drawList();
		return;
	}
	if (a === 'move') {
		const to = await chooseFolder(sel);
		if (to != null) moveTo(sel.map((i) => i.n), to);
		return;
	}
	if (a === 'delete') {
		const free = sel.filter((it) => !locked(it));
		if (!free.length) return;
		let files = 0, folders = 0, bytes = 0;
		for (const it of free) {
			if (!it.d) { files++; bytes += it.s; continue; }
			const j = await api('/api/op', null, { op: 'count', dir: S.dir, name: it.n });
			if (!j.ok) return say('DELETE', j.msg);
			files += j.files; folders += j.folders + 1; bytes += j.bytes;
		}
		const what = free.length === 1 ? free[0].n + (free[0].d ? '/' : '') : free.length + ' items';
		const inside = folders ? `${folders} ${folders === 1 ? 'folder' : 'folders'} and ${files} ${files === 1 ? 'file' : 'files'}, ${size(bytes)}` : size(bytes);
		const r = await dialog({ title: 'DELETE', lines: [['Delete ' + what + '?', 'q'], [inside + '. This can\'t be undone.', 'd']], buttons: ['DELETE', 'CANCEL'], def: 1, cancel: 1 });
		if (r.button !== 0) return;
		for (const it of free) {
			const j = await api('/api/op', null, { op: 'rm', dir: S.dir, name: it.n });
			if (!j.ok) { await say('DELETE', j.msg); break; }
		}
		await load(S.dir, true);
	}
}

function download(items) {
	const files = items.filter((i) => !i.d);
	if (S.info.zip && (items.length > 1 || items.some((i) => i.d))) {
		const q = new URLSearchParams({ dir: S.dir, pin: S.pin });
		for (const it of items) q.append('n', it.n);
		location.href = '/zip?' + q;
		return;
	}
	const big = files.filter((i) => S.info.down && i.s > S.info.down);
	if (big.length) say('DOWNLOAD', big.map((i) => i.n).join(', ') + ': over ' + size(S.info.down) + ', too big for this server to send.');	// an older server's limit
	files.filter((i) => !big.includes(i)).forEach((it, k) => setTimeout(() => {
		const a = h('a', { href: fileUrl(join(S.dir, it.n)), download: it.n });
		document.body.append(a); a.click(); a.remove();
	}, k * 400));
}

// the folders to move into: a small browser of the card's folders
async function chooseFolder(sel) {
	let at = S.dir;
	const box = h('div', { class: 'folders' });
	const where = h('p', { class: 'q' });
	const node = h('div', {}, where, box);
	const fill = async () => {
		where.textContent = 'To SD:/' + (at ? at + '/' : '');
		const j = await api('/api/list', { dir: at });
		box.replaceChildren();
		if (at) box.append(h('div', { class: 'folder', text: '..', onclick: () => { at = at.includes('/') ? at.slice(0, at.lastIndexOf('/')) : ''; fill(); } }));
		for (const it of (j.items || []).filter((i) => i.d).sort((a, b) => a.n.localeCompare(b.n, undefined, { sensitivity: 'base' }))) {
			const path = join(at, it.n);
			if (at === S.dir && sel.some((s) => s.n === it.n)) continue;		// not into itself
			box.append(h('div', { class: 'folder', text: it.n + '/', onclick: () => { at = path; fill(); } }));
		}
	};
	await fill();
	const r = await dialog({ title: 'MOVE ' + (sel.length === 1 ? sel[0].n : sel.length + ' ITEMS'), node, buttons: ['MOVE HERE', 'CANCEL'], cancel: 1 });
	return r.button === 0 && at !== S.dir ? at : null;
}

async function moveTo(names, to) {
	for (const n of names) {
		const j = await api('/api/op', null, { op: 'move', dir: S.dir, name: n, to });
		if (!j.ok) { await say('MOVE', j.msg); break; }
	}
	await load(S.dir, true);
}

// ---- previews: pictures, text, the Spectrum's screens
async function preview(it) {
	const url = fileUrl(join(S.dir, it.n), true);
	const e = ext(it.n);
	let node;
	if (PICTURES.has(e)) node = h('img', { src: url, alt: it.n });
	else if (e === 'scr') {
		const buf = new Uint8Array(await (await fetch(url)).arrayBuffer());
		node = scr(buf);
	} else {
		if (it.s > 512 * 1024) return say(it.n, 'Over 512 KB: download it to read it.');
		const t = await (await fetch(url)).text();
		node = h('pre', { text: t });
	}
	const r = await dialog({ title: it.n, node, buttons: ['CLOSE', 'DOWNLOAD'] });
	if (r.button === 1) download([it]);
}

function scr(b) {		// 6144 bytes of pixels in the Spectrum's order, 768 of attributes
	const c = h('canvas', { width: 256, height: 192 });
	c.style.width = '512px';
	const g = c.getContext('2d'), img = g.createImageData(256, 192);
	const pal = [[0, 0, 0], [0, 0, 215], [215, 0, 0], [215, 0, 215], [0, 215, 0], [0, 215, 215], [215, 215, 0], [215, 215, 215]];
	for (let y = 0; y < 192; y++) for (let x = 0; x < 256; x++) {
		const addr = ((y & 0xC0) << 5) | ((y & 7) << 8) | ((y & 0x38) << 2) | (x >> 3);
		const at = b[6144 + (y >> 3) * 32 + (x >> 3)], bit = (b[addr] >> (7 - (x & 7))) & 1;
		const col = pal[bit ? at & 7 : (at >> 3) & 7].map((v) => (at & 64) && v ? 255 : v);
		img.data.set([...col, 255], (y * 256 + x) * 4);
	}
	g.putImageData(img, 0, 0);
	return c;
}

// ---- uploads: what was dropped or picked, folders made, files sent one at a time
$('pick').addEventListener('change', (e) => { send(S.dir, [...e.target.files].map((f) => ({ file: f, rel: f.name }))); e.target.value = ''; });
$('pickdir').addEventListener('change', (e) => { send(S.dir, [...e.target.files].map((f) => ({ file: f, rel: f.webkitRelativePath || f.name }))); e.target.value = ''; });

async function walk(entries) {
	const out = [], dirs = new Set();
	async function visit(entry, path) {
		if (entry.isFile) {
			try { out.push({ file: await new Promise((res, rej) => entry.file(res, rej)), rel: join(path, entry.name) }); }
			catch (e) { /* unreadable: left out */ }
		} else if (entry.isDirectory) {
			const p = join(path, entry.name);
			dirs.add(p);
			const reader = entry.createReader();
			for (;;) {
				const batch = await new Promise((res) => reader.readEntries(res, () => res([])));
				if (!batch.length) break;
				for (const e of batch) await visit(e, p);
			}
		}
	}
	for (const e of entries) await visit(e, '');
	return { files: out, dirs };
}

async function send(base, files, dirs) {
	dirs = new Set(dirs || []);
	for (const f of files) {
		const parts = f.rel.split('/');
		for (let k = 1; k < parts.length; k++) dirs.add(parts.slice(0, k).join('/'));
	}
	if (!files.length && !dirs.size) return;
	// what is there already, folder by folder (FAT's names are the same in either case)
	const there = new Map();
	for (const d of [''].concat([...dirs])) {
		const j = await api('/api/list', { dir: join(base, d) });
		there.set(d, new Map((j.ok ? j.items : []).map((i) => [i.n.toLowerCase(), i])));
	}
	for (const d of [...dirs].sort((a, b) => a.split('/').length - b.split('/').length)) {
		if (there.get(d.includes('/') ? d.slice(0, d.lastIndexOf('/')) : '').has(d.split('/').pop().toLowerCase())) continue;
		const j = await api('/api/op', null, { op: 'mkdir', dir: base, name: d });
		if (!j.ok) return say('UPLOAD', j.msg);
	}
	// files already there: asked about, one by one or all at once
	let all = null;
	const clashes = files.filter((f) => there.get(dirOf(f.rel)).has(nameOf(f.rel).toLowerCase()));
	let left = clashes.length;
	const jobs = [];
	for (const f of files) {
		const old = there.get(dirOf(f.rel)).get(nameOf(f.rel).toLowerCase());
		let skip = false;
		if (old) {
			left--;
			if (old.d) skip = 'a folder has that name';
			else if (all) skip = all === 'skip' && 'skipped';
			else {
				const r = await dialog({
					title: 'ALREADY ON THE CARD',
					lines: [[nameOf(f.rel) + ' is already in SD:/' + (join(base, dirOf(f.rel)) ? join(base, dirOf(f.rel)) + '/' : ''), 'q'],
						['on the card: ' + size(old.s) + (old.t ? ', ' + old.t : ''), 'd'],
						['yours: ' + size(f.file.size) + ', ' + stamp(f.file.lastModified), 'd']],
					buttons: ['REPLACE', 'SKIP'].concat(left > 0 ? ['REPLACE ALL (' + (left + 1) + ')', 'SKIP ALL'] : [])
				});
				if (r.button === 1) skip = 'skipped';
				if (r.button === 2) all = 'replace';
				if (r.button === 3) { all = 'skip'; skip = 'skipped'; }
			}
		}
		const x = { rel: f.rel, dir: join(base, dirOf(f.rel)), file: f.file, size: f.file.size, state: skip ? 'skip' : 'wait', msg: skip || '', loaded: 0 };
		if (!skip && S.info.up && f.file.size > S.info.up) { x.state = 'fail'; x.msg = 'over 4 GB: too big for the card (FAT32)'; }
		jobs.push(x);
	}
	S.xfers.push(...jobs);
	if (dirs.size) await load(S.dir, true);
	run();
}
const dirOf = (rel) => rel.includes('/') ? rel.slice(0, rel.lastIndexOf('/')) : '';
const nameOf = (rel) => rel.slice(rel.lastIndexOf('/') + 1);
function stamp(ms) {
	const d = new Date(ms), p = (n) => String(n).padStart(2, '0');
	return `${d.getFullYear()}-${p(d.getMonth() + 1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}`;
}

let current = null;
async function run() {
	if (S.running) return;
	S.running = true;
	S.cancel = false;
	S.batch = S.xfers.filter((x) => x.state === 'wait' || x.state === 'fail' || x.state === 'skip').filter((x) => !x.shown);
	S.batch.forEach((x) => { x.shown = true; });
	S.started = Date.now();
	S.justSent = S.justSent || new Set();
	document.body.classList.add('uploading');
	$('xcancel').textContent = 'CANCEL';
	drawXfer();
	let reloadAt = 0;
	for (;;) {
		const x = S.xfers.find((j) => j.state === 'wait');
		if (!x || S.cancel) break;
		x.state = 'up';
		drawXfer();
		const r = await upload(x);
		x.state = r.ok ? 'done' : (S.cancel ? 'cancelled' : 'fail');
		x.msg = r.ok ? '' : r.msg;
		if (r.ok) { x.loaded = x.size; S.justSent.add(join(x.dir, nameOf(x.rel))); }
		drawXfer();
		if (Date.now() > reloadAt) { reloadAt = Date.now() + 1500; load(S.dir, true); }
	}
	for (const x of S.xfers) if (x.state === 'wait' && S.cancel) { x.state = 'cancelled'; x.msg = 'cancelled'; }
	S.running = false;
	$('xcancel').textContent = 'CLOSE';
	drawXfer();
	load(S.dir, true);
	// all sent: the panel goes after a few seconds (failures stay until CLOSE)
	if (!(S.batch || []).some((x) => x.state === 'fail')) setTimeout(() => { if (!S.running) document.body.classList.remove('uploading'); }, 6000);
}

function upload(x) {
	return new Promise((resolve) => {
		const r = new XMLHttpRequest();
		current = r;
		r.open('PUT', '/api/put?' + new URLSearchParams({ path: join(x.dir, nameOf(x.rel)), pin: S.pin }));
		r.upload.onprogress = (e) => { x.loaded = e.loaded; drawXferSoon(); };
		r.onload = () => {
			current = null;
			let j;
			try { j = JSON.parse(r.responseText); } catch (e) { j = { ok: 0, msg: r.status === 413 ? 'too big for this server' : 'the Pi answered ' + r.status }; }
			if (j.pin) { askPin(j).then(() => upload(x).then(resolve)); return; }
			resolve(j);
		};
		r.onerror = () => { current = null; resolve({ ok: 0, msg: 'the connection broke' }); };
		r.onabort = () => { current = null; resolve({ ok: 0, msg: 'cancelled' }); };
		r.send(x.file);				// the file's bytes, streamed to the card by the Pi
	});
}

$('xcancel').addEventListener('click', () => {
	if (S.running) { S.cancel = true; if (current) current.abort(); return; }
	document.body.classList.remove('uploading');
});

let xferTimer = 0;
function drawXferSoon() { if (!xferTimer) xferTimer = setTimeout(() => { xferTimer = 0; drawXfer(); }, 200); }
function drawXfer() {
	const B = S.batch || [];
	const done = B.filter((x) => x.state === 'done').length, failed = B.filter((x) => x.state === 'fail').length;
	const total = B.filter((x) => x.state !== 'skip').reduce((a, x) => a + x.size, 0);
	const sent = B.reduce((a, x) => a + (x.state === 'skip' ? 0 : x.loaded), 0);
	const secs = (Date.now() - S.started) / 1000, rate = secs > 0.5 ? sent / secs : 0;
	const live = B.filter((x) => x.state !== 'skip').length;
	$('xtitle').textContent = S.running ? `UPLOADING ${Math.min(done + failed + 1, live)} OF ${live}` : `SENT ${done} OF ${live}` + (failed ? `, ${failed} FAILED` : '');
	$('xinfo').textContent = `${size(sent)} of ${size(total)}` + (rate && S.running ? ` · ${size(rate)}/s · about ${Math.max(1, Math.round((total - sent) / rate))} s left` : '');
	const ul = $('xlist');
	ul.replaceChildren();
	const order = B.filter((x) => x.state !== 'wait').concat(B.filter((x) => x.state === 'wait'));
	const first = Math.max(0, order.findIndex((x) => x.state === 'up' || x.state === 'wait') - 3);
	const shown = order.slice(first, first + 6);
	for (const x of shown) ul.append(xferLine(x, true));
	if (order.length > first + 6) ul.append(h('li', { class: 'wait' }, h('span', { class: 'm' }), h('span', { class: 'f', text: 'and ' + (order.length - first - 6) + ' more' })));
	if (S.section === 'xfers') drawXfers();
}
function xferLine(x, bar) {
	const mark = { done: '✓', fail: '!', up: '›', skip: '-', cancelled: '-' }[x.state] || '';
	const li = h('li', { class: { done: 'done', fail: 'fail', wait: 'wait', skip: 'wait', cancelled: 'wait' }[x.state] || '' },
		h('span', { class: 'm', text: mark }),
		h('span', { class: 'f', text: 'SD:/' + join(x.dir, nameOf(x.rel)) + (x.msg ? ': ' + x.msg : '') }));
	if (x.state === 'fail' && !/too big/.test(x.msg)) li.append(h('span', { class: 'z' }, h('button', { text: 'RETRY', onclick: () => { x.state = 'wait'; x.msg = ''; x.shown = false; run(); } })));
	else li.append(h('span', { class: 'z', text: size(x.size) }));
	if (bar) li.append(h('span', { class: 'p' }, h('span', { style: `width:${x.size ? Math.round(100 * x.loaded / x.size) : 100}%` })));
	return li;
}

// ---- dragging: files and folders from the computer onto the list or a folder's row; rows onto a folder or the path
let dragDepth = 0;
const fromOutside = (e) => [...(e.dataTransfer.types || [])].includes('Files');
const rowsDragged = (e) => [...(e.dataTransfer.types || [])].includes('text/x-rm-rows');
function folderUnder(e) {
	const tr = e.target.closest && e.target.closest('#list tr');
	if (!tr) return null;
	const it = S.view[+tr.dataset.i];
	return it && it.d ? { tr, path: it.up ? (S.dir.includes('/') ? S.dir.slice(0, S.dir.lastIndexOf('/')) : '') : join(S.dir, it.n) } : null;
}
function markTarget(t) {
	document.querySelectorAll('.target').forEach((x) => x.classList.remove('target'));
	if (t && t.tr) t.tr.classList.add('target');
	if (t && t.a) t.a.classList.add('target');
}
const main = $('main');
main.addEventListener('dragenter', (e) => {
	if (!fromOutside(e)) return;
	e.preventDefault();
	if (dragDepth++ === 0) document.body.classList.add('dragging');
	$('dropwhat').textContent = e.dataTransfer.items.length ? e.dataTransfer.items.length + (e.dataTransfer.items.length === 1 ? ' item' : ' items') : '';
});
main.addEventListener('dragleave', (e) => {
	if (!fromOutside(e)) return;
	if (--dragDepth <= 0) { dragDepth = 0; document.body.classList.remove('dragging'); markTarget(null); }
});
main.addEventListener('dragover', (e) => {
	if (!fromOutside(e) && !rowsDragged(e)) return;
	const t = folderUnder(e);
	if (rowsDragged(e) && !t) return;
	e.preventDefault();
	e.dataTransfer.dropEffect = rowsDragged(e) ? 'move' : 'copy';
	markTarget(t);
	if (fromOutside(e)) $('dropwhere').textContent = 'SD:/' + ((t ? t.path : S.dir) ? (t ? t.path : S.dir) + '/' : '');
});
main.addEventListener('drop', (e) => {
	const t = folderUnder(e);
	if (rowsDragged(e)) {
		e.preventDefault();
		markTarget(null);
		if (t) moveTo(JSON.parse(e.dataTransfer.getData('text/x-rm-rows')), t.path);
		return;
	}
	if (!fromOutside(e)) return;
	e.preventDefault();
	dragDepth = 0;
	document.body.classList.remove('dragging');
	markTarget(null);
	const base = t ? t.path : S.dir;
	// the entries must be taken now, inside the event; read afterwards
	const items = [...e.dataTransfer.items].filter((i) => i.kind === 'file');
	const entries = items.map((i) => (i.webkitGetAsEntry ? i.webkitGetAsEntry() : null));
	const loose = items.map((i, k) => entries[k] ? null : i.getAsFile()).filter(Boolean);
	const fallback = entries.some(Boolean) || loose.length ? [] : [...e.dataTransfer.files];
	(async () => {
		const w = await walk(entries.filter(Boolean));
		const files = w.files.concat(loose.concat(fallback).map((f) => ({ file: f, rel: f.name })));
		send(base, files, w.dirs);
	})();
});
$('list').addEventListener('dragstart', (e) => {
	const i = rowOf(e);
	const it = S.view[i];
	if (!it || locked(it)) { e.preventDefault(); return; }
	if (!S.sel.has(it.n)) { S.sel = new Set([it.n]); markSel(); }
	e.dataTransfer.setData('text/x-rm-rows', JSON.stringify([...S.sel]));
	e.dataTransfer.effectAllowed = 'move';
});
const crumbs = $('crumbs');
crumbs.addEventListener('dragover', (e) => {
	const a = e.target.closest('a');
	if (!a || !rowsDragged(e) || a.dataset.path === S.dir) return;
	e.preventDefault();
	markTarget({ a });
});
crumbs.addEventListener('dragleave', () => markTarget(null));
crumbs.addEventListener('drop', (e) => {
	const a = e.target.closest('a');
	if (!a || !rowsDragged(e)) return;
	e.preventDefault();
	markTarget(null);
	moveTo(JSON.parse(e.dataTransfer.getData('text/x-rm-rows')), a.dataset.path);
});
// a drop outside the list doesn't open the file in the tab
window.addEventListener('dragover', (e) => { if (fromOutside(e)) e.preventDefault(); });
window.addEventListener('drop', (e) => { if (fromOutside(e)) e.preventDefault(); });

// ---- the sections
function show(s) {
	S.section = s;
	for (const id of ['files', 'xfers', 'about']) $(id).classList.toggle('on', id === s);
	document.querySelectorAll('[data-s]').forEach((a) => a.classList.toggle('on', a.dataset.s === s));
	if (s === 'xfers') drawXfers();
	if (s === 'about') drawAbout();
	if (s === 'files') main.focus();
}
document.querySelectorAll('[data-s]').forEach((a) => a.addEventListener('click', (e) => { e.preventDefault(); show(a.dataset.s); }));

async function drawXfers() {
	const ul = $('xall');
	ul.replaceChildren();
	if (!S.xfers.length) ul.append(h('li', { class: 'dim', text: 'Nothing sent from this browser yet.' }));
	for (const x of S.xfers.slice().reverse()) { const li = xferLine(x, false); li.classList.add('x'); ul.append(li); }
	const j = await api('/api/state', { dir: S.dir });
	if (!j.ok) return;
	$('pinow').textContent = j.now ? 'Now: ' + j.now : `${j.written} written, ${j.read} read, ${j.deleted} deleted, ${j.failed} failed since the server started.`;
	$('pirecent').replaceChildren(...(j.recent || []).map((t) => h('li', { text: t })));
}

function drawAbout() {
	const I = S.info;
	$('atitle').textContent = I.title.toUpperCase();
	const rows = [['APP', I.title + (I.version ? ' ' + I.version : '')], ['BOARD', I.board], ['ADDRESS', location.host],
		['CARD', $('free').textContent || '-'],
		['SENDS', I.zip ? 'any size, folders as ZIP' : `uploads up to ${size(I.up)} a file, downloads up to ${size(I.down)}`],
		['PIN', I.pin ? 'asked once by each browser' : 'off']];
	$('adl').replaceChildren(...rows.flatMap(([k, v]) => [h('dt', { text: k }), h('dd', { text: v || '-' })]));
	$('asafe').textContent = (I.pin ? 'Anyone on this network with the PIN shown on the TV' : 'Anyone on this network') +
		' can read and change the card while the file server is on. The boot files can\'t be changed from here; turn the server off in NETWORK when done.';
}

// ---- the live list: the folder's signature asked every few seconds; a change on the card shows without reloading
async function poll() {
	for (;;) {
		await sleep(2500);
		if (document.hidden || S.dialog || S.section !== 'files' || S.running) continue;
		const j = await api('/api/state', { dir: S.dir });
		if (j.ok && j.sig !== S.sig) load(S.dir, true);
	}
}

// ---- the start
(async function start() {
	const hash = location.hash;
	const m = /pin=(\d+)/.exec(hash);
	try { S.pin = (m && m[1]) || localStorage.getItem(PIN_KEY) || ''; } catch (e) { S.pin = m ? m[1] : ''; }
	if (m) { try { localStorage.setItem(PIN_KEY, S.pin); } catch (e) { /* private window */ } }
	const r = await fetch('/api/info').catch(() => null);
	S.info = r ? await r.json() : { name: 'FILES', title: 'Files', deco: {}, play: [] };
	drawHeader();
	const dir = !m && hash.startsWith('#/') ? dirOfHash(hash) : '';
	await load(dir, false);
	main.focus();
	poll();
})();
window.addEventListener('hashchange', () => {
	if (location.hash.startsWith('#/')) { const d = dirOfHash(location.hash); if (d !== S.dir) load(d, false); }
});
