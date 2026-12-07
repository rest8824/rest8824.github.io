const state = {
  today: new Date(),
  viewYear: new Date().getFullYear(),
  viewMonth: new Date().getMonth(), // 0 ~ 11
  selectedDateStr: formatDate(new Date()),
  data: {
    holidays: {},
    academic: {},
    classes: {},
    menu: {},
    schedule: {}
  }
};

const WEEKDAY_NAMES = ['일', '월', '화', '수', '목', '금', '토'];

function formatDate(date) {
  const y = date.getFullYear();
  const m = String(date.getMonth() + 1).padStart(2, '0');
  const d = String(date.getDate()).padStart(2, '0');
  return `${y}-${m}-${d}`;
}

function parseDateStr(dateStr) {
  const [y, m, d] = dateStr.split('-').map(Number);
  return new Date(y, m - 1, d);
}

async function loadJson(path) {
  try {
    const res = await fetch(path);
    if (!res.ok) return {};
    return await res.json();
  } catch (e) {
    console.warn(`데이터 로드 실패 (${path}):`, e);
    return {};
  }
}

async function init() {
  const [holidays, academic, classes, menu, schedule] = await Promise.all([
    loadJson('./holidays.json'),
    loadJson('./academic.json'),
    loadJson('./classes.json'),
    loadJson('./menu.json'),
    loadJson('./schedule.json')
  ]);

  state.data = { holidays, academic, classes, menu, schedule };

  bindEvents();
  renderAll();
}

function bindEvents() {
  document.getElementById('prevBtn').addEventListener('click', () => {
    state.viewMonth -= 1;
    if (state.viewMonth < 0) {
      state.viewMonth = 11;
      state.viewYear -= 1;
    }
    renderCalendar();
  });

  document.getElementById('nextBtn').addEventListener('click', () => {
    state.viewMonth += 1;
    if (state.viewMonth > 11) {
      state.viewMonth = 0;
      state.viewYear += 1;
    }
    renderCalendar();
  });

  document.getElementById('todayBtn').addEventListener('click', () => {
    const now = new Date();
    state.today = now;
    state.viewYear = now.getFullYear();
    state.viewMonth = now.getMonth();
    state.selectedDateStr = formatDate(now);
    renderAll();
  });
}

function renderAll() {
  renderCalendar();
  renderDetail();
}

function renderCalendar() {
  const titleEl = document.getElementById('currentMonthTitle');
  const gridEl = document.getElementById('calendarDays');

  titleEl.textContent = `${state.viewYear}년 ${state.viewMonth + 1}월`;
  gridEl.innerHTML = '';

  const firstDay = new Date(state.viewYear, state.viewMonth, 1);
  const lastDay = new Date(state.viewYear, state.viewMonth + 1, 0);

  const startDayOfWeek = firstDay.getDay();
  const totalDays = lastDay.getDate();
  const prevLastDay = new Date(state.viewYear, state.viewMonth, 0).getDate();

  const todayStr = formatDate(state.today);

  // 이전 달 빈칸 채우기
  for (let i = startDayOfWeek - 1; i >= 0; i--) {
    const dayNum = prevLastDay - i;
    const dateObj = new Date(state.viewYear, state.viewMonth - 1, dayNum);
    gridEl.appendChild(createDayCell(dateObj, true, todayStr));
  }

  // 현재 달 날짜 채우기
  for (let d = 1; d <= totalDays; d++) {
    const dateObj = new Date(state.viewYear, state.viewMonth, d);
    gridEl.appendChild(createDayCell(dateObj, false, todayStr));
  }

  // 다음 달 빈칸 채우기 (7열 맞추기)
  const totalCells = startDayOfWeek + totalDays;
  const remainCells = totalCells % 7 === 0 ? 0 : 7 - (totalCells % 7);
  for (let d = 1; d <= remainCells; d++) {
    const dateObj = new Date(state.viewYear, state.viewMonth + 1, d);
    gridEl.appendChild(createDayCell(dateObj, true, todayStr));
  }
}

function createDayCell(dateObj, isOtherMonth, todayStr) {
  const dateStr = formatDate(dateObj);
  const dayOfWeek = dateObj.getDay();
  const holidayName = state.data.holidays[dateStr];
  const academicName = state.data.academic[dateStr];

  const cell = document.createElement('div');
  cell.className = 'day-cell';

  if (isOtherMonth) cell.classList.add('other-month');
  if (dayOfWeek === 0) cell.classList.add('sun');
  if (dayOfWeek === 6) cell.classList.add('sat');
  if (holidayName) cell.classList.add('holiday');
  if (dateStr === todayStr) cell.classList.add('is-today');
  if (dateStr === state.selectedDateStr) cell.classList.add('is-selected');

  const numEl = document.createElement('div');
  numEl.className = 'day-num';
  numEl.textContent = dateObj.getDate();
  cell.appendChild(numEl);

  if (holidayName) {
    const hLabel = document.createElement('div');
    hLabel.className = 'cell-label holiday-text';
    hLabel.textContent = holidayName;
    cell.appendChild(hLabel);
  }

  if (academicName) {
    const aLabel = document.createElement('div');
    aLabel.className = 'cell-label academic-text';
    aLabel.textContent = academicName;
    cell.appendChild(aLabel);
  }

  cell.addEventListener('click', () => {
    state.selectedDateStr = dateStr;
    if (isOtherMonth) {
      state.viewYear = dateObj.getFullYear();
      state.viewMonth = dateObj.getMonth();
    }
    renderAll();
  });

  return cell;
}

function renderDetail() {
  const dateStr = state.selectedDateStr;
  const dateObj = parseDateStr(dateStr);
  const weekday = WEEKDAY_NAMES[dateObj.getDay()];

  document.getElementById('selectedDateTitle').textContent =
    `${dateObj.getFullYear()}년 ${dateObj.getMonth() + 1}월 ${dateObj.getDate()}일 (${weekday})`;

  const badgesEl = document.getElementById('selectedBadges');
  const contentEl = document.getElementById('detailContent');
  badgesEl.innerHTML = '';
  contentEl.innerHTML = '';

  const holidayName = state.data.holidays[dateStr];
  const academicName = state.data.academic[dateStr];
  const schedules = state.data.schedule[dateStr] || [];
  const classes = state.data.classes[dateStr] || [];
  const menus = state.data.menu[dateStr] || [];

  // 상단 뱃지 (공휴일, 학사일정)
  if (holidayName) {
    badgesEl.innerHTML += `<span class="badge holiday">${holidayName}</span>`;
  }
  if (academicName) {
    badgesEl.innerHTML += `<span class="badge academic">${academicName}</span>`;
  }

  let hasAnyContent = Boolean(holidayName || academicName);

  // 1. 과제 및 개인 스케줄 (중요하므로 기본 펼침)
  if (schedules.length > 0) {
    hasAnyContent = true;
    const items = schedules.map((item) => `<li>${item}</li>`).join('');
    contentEl.innerHTML += `
      <div class="info-card">
        <div class="info-card-header">과제 · 일정 (${schedules.length})</div>
        <div class="info-card-body">
          <ul class="schedule-list">${items}</ul>
        </div>
      </div>
    `;
  }

  // 2. 수업 시간표 (정보가 길 수 있어 접이식으로 구성, 기본 펼침 상태 원하면 open 속성 추가)
  if (classes.length > 0) {
    hasAnyContent = true;
    const items = classes
      .map(
        (c) => `
        <li>
          <span class="class-time">${c.time || ''}</span>
          <span class="class-subject">${c.subject || ''}</span>
          ${c.room ? `<span class="class-room">강의실: ${c.room}</span>` : ''}
        </li>
      `
      )
      .join('');

    contentEl.innerHTML += `
      <details class="info-card" open>
        <summary class="info-card-header">수업 시간표 (${classes.length})</summary>
        <div class="info-card-body">
          <ul class="class-list">${items}</ul>
        </div>
      </details>
    `;
  }

  // 3. 식당 메뉴 (기본 접힘 상태로 두어 화면 복잡도 최소화)
  if (menus.length > 0) {
    hasAnyContent = true;
    const items = menus.map((m) => `<li>${m}</li>`).join('');
    contentEl.innerHTML += `
      <details class="info-card">
        <summary class="info-card-header">식당 점심 메뉴</summary>
        <div class="info-card-body">
          <ul class="menu-list">${items}</ul>
        </div>
      </details>
    `;
  }

  if (!hasAnyContent) {
    contentEl.innerHTML = `<div class="empty-message">등록된 일정이나 정보가 없습니다.</div>`;
  }
}

init();
