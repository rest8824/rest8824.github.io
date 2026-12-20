/* 경로: web/school-calendar/script.js
 * 데이터는 모두 같은 폴더의 JSON 파일에서 읽습니다. (형식 설명: README.md)
 */
(() => {
  'use strict';

  const SITE_MENU_URL = 'https://www.kopo.ac.kr/kangseo/index.do';
  const WD = ['일', '월', '화', '수', '목', '금', '토'];
  const WEEK_KEYS = ['sun', 'mon', 'tue', 'wed', 'thu', 'fri', 'sat'];
  const TYPE_COLOR = { '과제': 'var(--t-task)', '현장학습': 'var(--t-field)', '견학': 'var(--t-tour)', '시험': 'var(--t-exam)' };
  const DDAY_TYPES = new Set(['과제', '현장학습', '견학', '시험']);
  const DEFAULT_BELLS = {
    1: ['09:00', '09:50'], 2: ['10:00', '10:50'], 3: ['11:00', '11:50'],
    4: ['12:00', '12:50'], 5: ['12:50', '13:40'], 6: ['13:50', '14:40'],
    7: ['14:50', '15:40'], 8: ['15:50', '16:40'], 9: ['16:50', '17:40']
  };

  /* ---------- 유틸 ---------- */
  const $ = (sel, root = document) => root.querySelector(sel);
  const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
  const pad = (n) => String(n).padStart(2, '0');
  const fmt = (d) => `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}`;
  const parse = (s) => { const [y, m, d] = s.split('-').map(Number); return new Date(y, m - 1, d); };
  const addDays = (s, n) => { const d = parse(s); d.setDate(d.getDate() + n); return fmt(d); };
  const diffDays = (a, b) => Math.round((parse(a) - parse(b)) / 86400000);
  const toMin = (t) => { const [h, m] = String(t).split(':').map(Number); return h * 60 + (m || 0); };
  const todayStr = () => fmt(new Date());
  const md = (s) => { const d = parse(s); return `${d.getMonth() + 1}/${d.getDate()}(${WD[d.getDay()]})`; };

  /* ---------- 상태 ---------- */
  const now0 = new Date();
  const state = {
    viewYear: now0.getFullYear(),
    viewMonth: now0.getMonth(),
    selected: fmt(now0),
    tab: null,
    modalOpen: false,
    renderedToday: fmt(now0),
    lastFocus: null,
    closeTimer: null,
    ticker: null,
    data: { holidays: {}, academic: { items: [], byDate: {} }, events: {}, menu: {}, tt: null, overrides: {} }
  };

  /* ---------- 데이터 로드 ---------- */
  async function loadJson(path) {
    try {
      const res = await fetch(path, { cache: 'no-cache' });
      if (res.status === 404) return { data: null };
      if (!res.ok) throw new Error(`HTTP ${res.status}`);
      return { data: await res.json() };
    } catch (e) {
      console.warn(`[학사달력] ${path} 불러오기 실패`, e);
      return { data: null, error: `${path} 파일을 읽지 못했습니다. 쉼표·따옴표 등 JSON 문법을 확인해 주세요.` };
    }
  }

  function normalizeAcademic(raw) {
    let list = [];
    if (Array.isArray(raw)) list = raw;
    else if (raw && typeof raw === 'object') {
      list = Object.entries(raw).map(([k, v]) => (typeof v === 'string' ? { start: k, title: v } : { start: k, ...v }));
    }
    const items = [];
    const byDate = {};
    for (const it of list) {
      if (!it || !it.start || !it.title) continue;
      const item = {
        title: String(it.title), start: it.start, end: it.end || it.start,
        tentative: !!it.tentative, noClass: !!it.noClass, note: it.note || ''
      };
      items.push(item);
      let d = item.start;
      for (let i = 0; i < 500 && d <= item.end; i++) {
        (byDate[d] = byDate[d] || []).push(item);
        d = addDays(d, 1);
      }
    }
    return { items, byDate };
  }

  function normalizeEvents(raw) {
    const out = {};
    for (const [d, arr] of Object.entries(raw || {})) {
      const list = Array.isArray(arr) ? arr : [arr];
      out[d] = list
        .map((e) => (typeof e === 'string'
          ? { type: '기타', title: e }
          : { type: e.type || '기타', title: e.title || '', time: e.time || '', place: e.place || '', note: e.note || '' }))
        .filter((e) => e.title)
        .sort((a, b) => String(a.time || '99').localeCompare(String(b.time || '99')));
    }
    return out;
  }

  function normalizeMenu(raw) {
    const out = {};
    for (const [d, v] of Object.entries(raw || {})) {
      const arr = (Array.isArray(v) ? v : [v]).map((s) => String(s).trim()).filter(Boolean);
      if (arr.length) out[d] = arr;
    }
    return out;
  }

  function normalizeTimetable(raw) {
    const tt = { department: '', notice: '', bells: { ...DEFAULT_BELLS }, lunch: [4], terms: [] };
    if (!raw) return tt;
    tt.department = raw.department || '';
    tt.notice = raw.notice || '';
    if (raw.bells) tt.bells = { ...raw.bells };
    if (Array.isArray(raw.lunch)) tt.lunch = raw.lunch.map(Number);
    tt.terms = (Array.isArray(raw.terms) ? raw.terms : []).filter((t) => t && t.start && t.end).map((t) => ({ ...t }));
    for (const t of tt.terms) {
      if (!t.week && t.sameAs) {
        const src = tt.terms.find((x) => x.name === t.sameAs);
        if (src && src.week) t.week = src.week;
      }
    }
    return tt;
  }

  /* ---------- 날짜별 정보 계산 ---------- */
  function periodRange(p) {
    const m = String(p).match(/^\s*(\d+)\s*(?:[-~]\s*(\d+))?\s*$/);
    if (!m) return null;
    const a = Number(m[1]);
    const b = m[2] ? Number(m[2]) : a;
    return [Math.min(a, b), Math.max(a, b)];
  }

  function buildTimetable(dateStr) {
    const { tt, overrides, holidays, academic } = state.data;
    const d = parse(dateStr);
    const dow = d.getDay();
    const weekend = dow === 0 || dow === 6;
    const ov = overrides[dateStr] || null;
    const term = tt.terms.find((t) => dateStr >= t.start && dateStr <= t.end) || null;
    const result = { rows: [], count: 0, first: '', last: '', reason: '', note: ov && ov.note ? ov.note : '', term };

    let lessons = [];
    const explicit = ov && (Array.isArray(ov.replace) || Array.isArray(ov.add));
    if (ov && ov.off) {
      result.reason = typeof ov.off === 'string' ? ov.off : '휴강';
    } else if (!explicit && weekend) {
      result.reason = '주말에는 수업이 없습니다.';
    } else if (!explicit && holidays[dateStr]) {
      result.reason = `${holidays[dateStr]} · 수업이 없는 날입니다.`;
    } else if (!explicit && (academic.byDate[dateStr] || []).some((a) => a.noClass)) {
      const a = academic.byDate[dateStr].find((x) => x.noClass);
      result.reason = `${a.title} · 수업이 없는 기간입니다.`;
    } else if (!explicit && !term) {
      result.reason = '등록된 시간표가 없는 기간입니다.';
    } else {
      const base = term && term.week ? term.week[WEEK_KEYS[dow]] || [] : [];
      lessons = ov && Array.isArray(ov.replace) ? ov.replace.slice() : base.slice();
      if (ov && Array.isArray(ov.add)) lessons = lessons.concat(ov.add);
    }

    const rows = [];
    for (const l of lessons) {
      const r = periodRange(l.periods);
      if (!r || !tt.bells[r[0]] || !tt.bells[r[1]]) continue;
      rows.push({
        kind: 'class', a: r[0], b: r[1],
        start: tt.bells[r[0]][0], end: tt.bells[r[1]][1],
        subject: l.subject || '', room: l.room || '', teacher: l.teacher || '', note: l.note || ''
      });
    }
    rows.sort((x, y) => x.a - y.a);

    if (rows.length) {
      const uncovered = tt.lunch.filter((n) => tt.bells[n] && !rows.some((r) => n >= r.a && n <= r.b)).sort((x, y) => x - y);
      const groups = [];
      for (const n of uncovered) {
        const g = groups[groups.length - 1];
        if (g && n === g[g.length - 1] + 1) g.push(n); else groups.push([n]);
      }
      for (const g of groups) {
        rows.push({ kind: 'lunch', a: g[0], b: g[g.length - 1], start: tt.bells[g[0]][0], end: tt.bells[g[g.length - 1]][1] });
      }
      rows.sort((x, y) => toMin(x.start) - toMin(y.start));
      const classRows = rows.filter((r) => r.kind === 'class');
      result.count = classRows.reduce((s, r) => s + (r.b - r.a + 1), 0);
      result.first = classRows[0].start;
      result.last = classRows.reduce((m, r) => (toMin(r.end) > toMin(m) ? r.end : m), classRows[0].end);
    }
    result.rows = rows;
    return result;
  }

  function getDayInfo(dateStr) {
    const { holidays, academic, events, menu } = state.data;
    const menuAll = menu[dateStr] || [];
    const isAllergy = (s) => /^\s*(알러지|알레르기)/.test(s);
    return {
      dateStr,
      date: parse(dateStr),
      holiday: holidays[dateStr] || '',
      academic: academic.byDate[dateStr] || [],
      events: events[dateStr] || [],
      menuMain: menuAll.filter((s) => !isAllergy(s)),
      menuAllergy: menuAll.filter(isAllergy),
      tt: buildTimetable(dateStr)
    };
  }

  function defaultTab(info) {
    if (info.events.length || info.academic.length) return 'events';
    if (info.tt.rows.length) return 'timetable';
    if (info.menuMain.length) return 'menu';
    return 'events';
  }

  function ddayText(dateStr) {
    const n = diffDays(dateStr, todayStr());
    if (n > 0) return `D-${n}`;
    if (n === 0) return 'D-Day';
    return '';
  }

  /* ---------- 달력 렌더 ---------- */
  function renderCalendar() {
    const gridEl = $('#calendarDays');
    const y = state.viewYear;
    const m = state.viewMonth;
    $('#monthTitle').textContent = `${y}년 ${m + 1}월`;
    const input = $('#monthInput');
    if (input) input.value = `${y}-${pad(m + 1)}`;

    const first = new Date(y, m, 1);
    const start = new Date(y, m, 1 - first.getDay());
    const total = Math.ceil((first.getDay() + new Date(y, m + 1, 0).getDate()) / 7) * 7;
    const frag = document.createDocumentFragment();
    const today = todayStr();
    state.renderedToday = today;

    for (let i = 0; i < total; i++) {
      const d = new Date(start.getFullYear(), start.getMonth(), start.getDate() + i);
      frag.appendChild(createCell(d, d.getMonth() !== m, today));
    }
    gridEl.innerHTML = '';
    gridEl.appendChild(frag);
  }

  function createCell(date, other, today) {
    const dateStr = fmt(date);
    const dow = date.getDay();
    const info = getDayInfo(dateStr);
    const cell = document.createElement('div');
    cell.className = 'day-cell';
    cell.dataset.date = dateStr;
    cell.tabIndex = 0;
    cell.setAttribute('role', 'button');
    if (other) cell.classList.add('other-month');
    if (dow === 0) cell.classList.add('sun');
    if (dow === 6) cell.classList.add('sat');
    if (info.holiday) cell.classList.add('holiday');
    if (dateStr === today) cell.classList.add('is-today');
    if (dateStr === state.selected) cell.classList.add('is-selected');

    let html = `<span class="day-num">${date.getDate()}</span>`;
    if (info.holiday) html += `<span class="lbl lbl-holiday">${esc(info.holiday)}</span>`;

    info.academic.slice(0, 2).forEach((a, idx) => {
      const single = a.start === a.end;
      const showText = single || dateStr === a.start || dow === 0 || date.getDate() === 1;
      const cls = `lbl lbl-academic${a.tentative ? ' tentative' : ''}${idx > 0 ? ' extra' : ''}${showText ? '' : ' cont'}`;
      html += `<span class="${cls}" title="${esc(a.title)}">${showText ? esc(a.title) : '&nbsp;'}</span>`;
    });

    info.events.slice(0, 2).forEach((e) => {
      html += `<span class="lbl lbl-event" style="--tc:${TYPE_COLOR[e.type] || 'var(--t-etc)'}" title="${esc(e.title)}">${esc(e.title)}</span>`;
    });
    if (info.events.length > 2) html += `<span class="lbl lbl-more">+${info.events.length - 2}건 더</span>`;

    const dots = [];
    if (info.academic.length) dots.push('var(--academic)');
    [...new Set(info.events.map((e) => e.type))].forEach((t) => dots.push(TYPE_COLOR[t] || 'var(--t-etc)'));
    if (info.menuMain.length) dots.push('var(--menu)');
    html += `<div class="dots" aria-hidden="true">${dots.map((c) => `<i class="dot" style="--c:${c}"></i>`).join('')}</div>`;

    if (info.menuMain.length) {
      html += `<div class="cell-menu" data-open-tab="menu" title="식단 보기">${esc(info.menuMain.slice(0, 4).join(' · '))}</div>`;
    }
    cell.innerHTML = html;

    const parts = [`${date.getMonth() + 1}월 ${date.getDate()}일 ${WD[dow]}요일`];
    if (info.holiday) parts.push(info.holiday);
    info.academic.forEach((a) => parts.push(a.title));
    if (info.events.length) parts.push(`일정 ${info.events.length}건`);
    if (info.menuMain.length) parts.push('식단 있음');
    cell.setAttribute('aria-label', parts.join(', '));
    return cell;
  }

  /* ---------- 이번 달 일정 목록 ---------- */
  function renderMonthList() {
    const y = state.viewYear;
    const m = state.viewMonth;
    const first = `${y}-${pad(m + 1)}-01`;
    const last = fmt(new Date(y, m + 1, 0));
    const { holidays, academic, events } = state.data;
    const rows = [];

    for (const [d, name] of Object.entries(holidays)) {
      if (d >= first && d <= last) rows.push({ date: d, label: md(d), title: name, kind: '공휴일', color: 'var(--holiday)', order: 0 });
    }
    for (const a of academic.items) {
      if (a.end < first || a.start > last) continue;
      const label = a.start === a.end ? md(a.start) : `${md(a.start)} ~ ${md(a.end)}`;
      rows.push({ date: a.start < first ? first : a.start, label, title: a.title + (a.tentative ? ' (예정)' : ''), kind: '학사', color: 'var(--academic)', order: 1 });
    }
    for (const [d, list] of Object.entries(events)) {
      if (d < first || d > last) continue;
      list.forEach((e) => rows.push({ date: d, label: md(d) + (e.time ? ` ${e.time}` : ''), title: e.title, kind: e.type, color: TYPE_COLOR[e.type] || 'var(--t-etc)', order: 2 }));
    }
    rows.sort((a, b) => a.date.localeCompare(b.date) || a.order - b.order);

    const ul = $('#monthList');
    if (!rows.length) {
      ul.innerHTML = '<li class="empty">이번 달에 등록된 일정이 없습니다.</li>';
      return;
    }
    ul.innerHTML = rows.map((r) => `
      <li><button type="button" data-date="${r.date}" style="--c:${r.color}">
        <span class="ml-date">${esc(r.label)}</span>
        <span class="ml-title">${esc(r.title)}</span>
        <span class="ml-kind">${esc(r.kind)}</span>
      </button></li>`).join('');
  }

  /* ---------- 모달 ---------- */
  function setSelected(dateStr, opts = {}) {
    state.selected = dateStr;
    const d = parse(dateStr);
    state.viewYear = d.getFullYear();
    state.viewMonth = d.getMonth();
    if (opts.fresh && !state.tab) state.tab = defaultTab(getDayInfo(dateStr));
    renderCalendar();
    renderMonthList();
    if (state.modalOpen) renderModal();
  }

  function shiftDay(n) { setSelected(addDays(state.selected, n)); }

  function openModal(dateStr, tab) {
    clearTimeout(state.closeTimer);
    state.lastFocus = document.activeElement;
    state.tab = tab || null;
    state.modalOpen = true;
    const modal = $('#modal');
    modal.hidden = false;
    document.body.classList.add('modal-open');
    setSelected(dateStr, { fresh: true });
    requestAnimationFrame(() => modal.classList.add('open'));
    clearInterval(state.ticker);
    state.ticker = setInterval(applyNow, 30000);
    $('#mClose').focus({ preventScroll: true });
  }

  function closeModal() {
    if (!state.modalOpen) return;
    state.modalOpen = false;
    const modal = $('#modal');
    modal.classList.remove('open');
    document.body.classList.remove('modal-open');
    clearInterval(state.ticker);
    const reduce = window.matchMedia('(prefers-reduced-motion: reduce)').matches;
    state.closeTimer = setTimeout(() => { modal.hidden = true; }, reduce ? 0 : 220);
    if (state.lastFocus && state.lastFocus.focus) state.lastFocus.focus({ preventScroll: true });
    renderCalendar();
  }

  function renderModal() {
    const info = getDayInfo(state.selected);
    const d = info.date;
    const dow = d.getDay();
    const today = todayStr();

    const title = $('#mTitle');
    title.textContent = `${d.getFullYear()}년 ${d.getMonth() + 1}월 ${d.getDate()}일 (${WD[dow]})`;
    title.className = `${dow === 0 ? 'sun' : ''} ${dow === 6 ? 'sat' : ''} ${info.holiday ? 'holiday' : ''}`.trim();

    let badges = '';
    if (state.selected === today) badges += '<span class="badge today">오늘</span>';
    if (info.holiday) badges += `<span class="badge holiday">${esc(info.holiday)}</span>`;
    $('#mBadges').innerHTML = badges;

    const evCount = info.academic.length + info.events.length;
    const counts = {
      events: evCount ? String(evCount) : '',
      timetable: info.tt.count ? `${info.tt.count}교시` : '',
      menu: info.menuMain.length ? '●' : ''
    };
    document.querySelectorAll('.tabs [role="tab"]').forEach((b) => {
      const t = b.dataset.tab;
      b.setAttribute('aria-selected', String(t === state.tab));
      b.tabIndex = t === state.tab ? 0 : -1;
      b.querySelector('.count').textContent = counts[t];
    });

    const panel = $('#panel');
    panel.setAttribute('aria-labelledby', `tab-${state.tab}`);
    panel.innerHTML = state.tab === 'timetable' ? renderTimetable(info) : state.tab === 'menu' ? renderMenu(info) : renderEvents(info);
    panel.scrollTop = 0;
    $('#mToday').hidden = state.selected === today;
    applyNow();
  }

  function renderEvents(info) {
    const items = [];
    if (info.holiday) {
      items.push(`<li class="item" style="--c:var(--holiday)"><span class="pill">공휴일</span><span class="item-title">${esc(info.holiday)}</span></li>`);
    }
    info.academic.forEach((a) => {
      const total = diffDays(a.end, a.start) + 1;
      const idx = diffDays(info.dateStr, a.start) + 1;
      const sub = [];
      if (total > 1) sub.push(`${md(a.start)} ~ ${md(a.end)} · ${idx}일째 (총 ${total}일)`);
      if (a.note) sub.push(esc(a.note));
      items.push(`<li class="item${a.tentative ? ' tentative' : ''}" style="--c:var(--academic)">
        <span class="pill">학사</span>
        <span class="item-title">${esc(a.title)}${a.tentative ? '<span class="tag-tent">(예정)</span>' : ''}</span>
        <span></span>
        ${sub.length ? `<span class="item-sub">${sub.join('<br>')}</span>` : ''}
      </li>`);
    });
    info.events.forEach((e) => {
      const sub = [e.time, e.place, e.note].filter(Boolean).map(esc).join(' · ');
      const dd = DDAY_TYPES.has(e.type) ? ddayText(info.dateStr) : '';
      items.push(`<li class="item" style="--c:${TYPE_COLOR[e.type] || 'var(--t-etc)'}">
        <span class="pill">${esc(e.type)}</span>
        <span class="item-title">${esc(e.title)}</span>
        <span class="dday">${dd}</span>
        ${sub ? `<span class="item-sub">${sub}</span>` : ''}
      </li>`);
    });
    if (!items.length) {
      return '<div class="empty-box"><p class="big">등록된 일정이 없습니다</p><p>과제나 행사가 생기면 events.json에 추가하세요.</p></div>';
    }
    return `<ul class="list">${items.join('')}</ul>`;
  }

  function periodLabel(r) { return r.a === r.b ? `${r.a}교시` : `${r.a}~${r.b}교시`; }

  function renderTimetable(info) {
    const tt = state.data.tt;
    const t = info.tt;
    let html = '';
    if (tt.notice) html += `<div class="notice">${esc(tt.notice)}</div>`;
    if (t.note) html += `<div class="note-chip">${esc(t.note)}</div>`;

    if (!t.rows.length) {
      const msg = t.reason || '수업이 없습니다.';
      return `${html}<div class="empty-box"><p class="big">수업 없음</p><p>${esc(msg)}</p></div>`;
    }

    html += `<div class="tt-summary"><strong>${t.count}교시 수업</strong><span>${t.first} ~ ${t.last}${t.term ? ` · ${esc(t.term.name || '')}` : ''}</span></div>`;
    html += '<ol class="tl">';
    for (const r of t.rows) {
      if (r.kind === 'lunch') {
        html += `<li class="lunch" data-s="${toMin(r.start)}" data-e="${toMin(r.end)}">
          <div class="tl-time"><b>${r.start}</b>${r.end}</div>
          <div class="tl-card"><div class="tl-subject">중식</div></div></li>`;
      } else {
        const meta = [r.room, r.teacher].filter(Boolean).map(esc).join(' · ');
        html += `<li data-s="${toMin(r.start)}" data-e="${toMin(r.end)}">
          <div class="tl-time"><b>${r.start}</b>${r.end}</div>
          <div class="tl-card">
            <div class="tl-subject">${esc(r.subject)}</div>
            ${meta ? `<div class="tl-meta">${meta}</div>` : ''}
            ${r.note ? `<div class="tl-meta">${esc(r.note)}</div>` : ''}
            <div class="tl-period">${periodLabel(r)}</div>
          </div></li>`;
      }
    }
    return `${html}</ol>`;
  }

  function renderMenu(info) {
    if (!info.menuMain.length) {
      return `<div class="empty-box">
        <p class="big">등록된 식단이 없습니다</p>
        <p>강서캠퍼스 홈페이지에서 확인하세요.<br>강서캠퍼스 &gt; 캠퍼스 생활 &gt; 식단 정보</p>
        <a class="btn-link" href="${SITE_MENU_URL}" target="_blank" rel="noopener">식단 정보 보러가기</a>
      </div>`;
    }
    let html = `<ul class="menu-list">${info.menuMain.map((s) => `<li>${esc(s)}</li>`).join('')}</ul>`;
    if (info.menuAllergy.length) html += `<div class="allergy">${info.menuAllergy.map(esc).join('<br>')}</div>`;
    return html;
  }

  /* 오늘 시간표에서 지금 진행 중인 수업 표시 */
  function applyNow() {
    if (!state.modalOpen) return;
    const items = document.querySelectorAll('.tl li');
    if (!items.length) return;
    const isToday = state.selected === todayStr();
    const n = new Date();
    const mins = n.getHours() * 60 + n.getMinutes();
    items.forEach((li) => {
      li.classList.remove('now', 'done');
      const chip = li.querySelector('.now-chip');
      if (chip) chip.remove();
      if (!isToday) return;
      const s = Number(li.dataset.s);
      const e = Number(li.dataset.e);
      if (mins >= s && mins < e) {
        li.classList.add('now');
        if (!li.classList.contains('lunch')) li.querySelector('.tl-card').insertAdjacentHTML('beforeend', '<span class="now-chip">진행 중</span>');
      } else if (mins >= e) {
        li.classList.add('done');
      }
    });
  }

  /* ---------- 이벤트 ---------- */
  function bind() {
    $('#prevBtn').addEventListener('click', () => changeMonth(-1));
    $('#nextBtn').addEventListener('click', () => changeMonth(1));
    $('#todayBtn').addEventListener('click', () => openModal(todayStr()));

    const input = $('#monthInput');
    const probe = document.createElement('input');
    probe.type = 'month';
    if (probe.type !== 'month') {
      input.remove();
    } else {
      input.addEventListener('change', () => {
        const [y, m] = input.value.split('-').map(Number);
        if (y && m) { state.viewYear = y; state.viewMonth = m - 1; renderCalendar(); renderMonthList(); }
      });
      input.addEventListener('click', () => { try { input.showPicker && input.showPicker(); } catch (e) { /* 무시 */ } });
    }

    const grid = $('#calendarDays');
    grid.setAttribute('role', 'group');
    grid.addEventListener('click', (e) => {
      const cell = e.target.closest('.day-cell');
      if (!cell) return;
      const tabEl = e.target.closest('[data-open-tab]');
      openModal(cell.dataset.date, tabEl ? tabEl.dataset.openTab : undefined);
    });
    grid.addEventListener('keydown', (e) => {
      if ((e.key === 'Enter' || e.key === ' ') && e.target.classList.contains('day-cell')) {
        e.preventDefault();
        openModal(e.target.dataset.date);
      }
    });

    $('#monthList').addEventListener('click', (e) => {
      const b = e.target.closest('button[data-date]');
      if (b) openModal(b.dataset.date, 'events');
    });

    $('#mPrev').addEventListener('click', () => shiftDay(-1));
    $('#mNext').addEventListener('click', () => shiftDay(1));
    $('#mClose').addEventListener('click', closeModal);
    $('#mToday').addEventListener('click', () => setSelected(todayStr()));
    $('#modal').addEventListener('click', (e) => { if (e.target.hasAttribute('data-close')) closeModal(); });

    document.querySelectorAll('.tabs [role="tab"]').forEach((b) => {
      b.addEventListener('click', () => { state.tab = b.dataset.tab; renderModal(); });
    });
    $('.tabs').addEventListener('keydown', (e) => {
      if (e.key !== 'ArrowRight' && e.key !== 'ArrowLeft') return;
      e.stopPropagation();
      const order = ['events', 'timetable', 'menu'];
      const i = order.indexOf(state.tab);
      state.tab = order[(i + (e.key === 'ArrowRight' ? 1 : 2)) % 3];
      renderModal();
      $(`#tab-${state.tab}`).focus();
    });

    document.addEventListener('keydown', (e) => {
      if (!state.modalOpen) return;
      if (e.key === 'Escape') { closeModal(); return; }
      if (e.key === 'ArrowLeft' && !e.target.closest('.tabs')) shiftDay(-1);
      if (e.key === 'ArrowRight' && !e.target.closest('.tabs')) shiftDay(1);
      if (e.key === 'Tab') {
        const f = [...$('.sheet').querySelectorAll('button:not([hidden]), a[href], [tabindex="0"]')].filter((el) => el.offsetParent !== null);
        if (!f.length) return;
        const firstEl = f[0];
        const lastEl = f[f.length - 1];
        if (e.shiftKey && document.activeElement === firstEl) { e.preventDefault(); lastEl.focus(); }
        else if (!e.shiftKey && document.activeElement === lastEl) { e.preventDefault(); firstEl.focus(); }
      }
    });

    // 좌우 스와이프로 전날/다음날
    let sx = 0, sy = 0;
    const sheet = $('.sheet');
    sheet.addEventListener('touchstart', (e) => { sx = e.touches[0].clientX; sy = e.touches[0].clientY; }, { passive: true });
    sheet.addEventListener('touchend', (e) => {
      const dx = e.changedTouches[0].clientX - sx;
      const dy = e.changedTouches[0].clientY - sy;
      if (Math.abs(dx) > 70 && Math.abs(dx) > Math.abs(dy) * 1.6) shiftDay(dx < 0 ? 1 : -1);
    }, { passive: true });

    // 탭을 오래 열어둔 뒤 날짜가 바뀌었을 때 오늘 표시 갱신
    document.addEventListener('visibilitychange', () => {
      if (document.visibilityState === 'visible' && todayStr() !== state.renderedToday) {
        renderCalendar();
        if (state.modalOpen) renderModal();
      }
    });
  }

  function changeMonth(n) {
    const d = new Date(state.viewYear, state.viewMonth + n, 1);
    state.viewYear = d.getFullYear();
    state.viewMonth = d.getMonth();
    renderCalendar();
    renderMonthList();
  }

  /* ---------- 시작 ---------- */
  async function init() {
    const names = ['holidays', 'academic', 'events', 'menu', 'timetable', 'timetable-overrides'];
    const res = await Promise.all(names.map((n) => loadJson(`./${n}.json`)));
    const [holidays, academic, events, menu, timetable, overrides] = res.map((r) => r.data);

    state.data = {
      holidays: holidays && typeof holidays === 'object' ? holidays : {},
      academic: normalizeAcademic(academic),
      events: normalizeEvents(events),
      menu: normalizeMenu(menu),
      tt: normalizeTimetable(timetable),
      overrides: overrides && typeof overrides === 'object' ? overrides : {}
    };

    const errors = res.map((r) => r.error).filter(Boolean);
    if (errors.length) {
      const box = document.createElement('div');
      box.className = 'load-error';
      box.setAttribute('role', 'alert');
      box.innerHTML = errors.map(esc).join('<br>');
      $('.app').prepend(box);
    }

    $('#deptName').textContent = state.data.tt.department ? `${state.data.tt.department} · 한국폴리텍대학 서울강서캠퍼스` : '한국폴리텍대학 서울강서캠퍼스';
    bind();
    renderCalendar();
    renderMonthList();
  }

  init();
})();
