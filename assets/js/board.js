/*
 * 게시판 목록 공용 스크립트 (index.html, page.html 에서 사용)
 * - data/posts.json 을 읽어 목록을 그립니다.
 * - <body data-show="public"> : listed 가 true 인 글만 표시 (메인)
 * - <body data-show="hidden"> : listed 가 false 인 글만 표시 (숨김 모음)
 */
(function () {
    const mode = document.body.dataset.show === 'hidden' ? 'hidden' : 'public';
    const listEl = document.getElementById('post-list');
    const filterEl = document.getElementById('filter-bar');
    const searchEl = document.getElementById('search-box');
    const emptyEl = document.getElementById('empty-msg');

    let categories = {};
    let rows = [];            // { el, category, text }
    let currentCategory = 'all';

    function showMessage(text) {
        emptyEl.textContent = text;
        emptyEl.style.display = 'block';
    }

    function buildRow(post, no) {
        const tr = document.createElement('tr');
        tr.dataset.href = post.path;

        const tdNo = document.createElement('td');
        tdNo.className = 'col-no';
        tdNo.textContent = no;

        const tdCat = document.createElement('td');
        tdCat.className = 'col-cat';
        const badge = document.createElement('span');
        badge.className = 'badge badge-' + post.category;
        badge.textContent = categories[post.category] || post.category;
        tdCat.appendChild(badge);

        const tdTitle = document.createElement('td');
        const a = document.createElement('a');
        a.className = 'post-title';
        a.href = post.path;
        a.textContent = post.title;
        tdTitle.appendChild(a);
        if (post.desc) {
            const desc = document.createElement('div');
            desc.className = 'post-desc';
            desc.textContent = post.desc;
            tdTitle.appendChild(desc);
        }

        const tdDate = document.createElement('td');
        tdDate.className = 'col-date';
        tdDate.textContent = post.date || '';

        tr.append(tdNo, tdCat, tdTitle, tdDate);
        return tr;
    }

    function buildFilters(usedCategories) {
        const make = (key, label) => {
            const b = document.createElement('button');
            b.type = 'button';
            b.className = 'filter-btn' + (key === currentCategory ? ' active' : '');
            b.textContent = label;
            b.addEventListener('click', () => {
                currentCategory = key;
                filterEl.querySelectorAll('.filter-btn').forEach(x => x.classList.remove('active'));
                b.classList.add('active');
                applyFilter();
            });
            return b;
        };
        filterEl.appendChild(make('all', '전체'));
        // 글이 하나라도 있는 분류만 버튼으로 만듭니다 (순서는 posts.json 의 categories 순서)
        Object.keys(categories).forEach(key => {
            if (usedCategories.has(key)) filterEl.appendChild(make(key, categories[key]));
        });
    }

    function applyFilter() {
        const keyword = searchEl.value.toLowerCase().trim();
        let visible = 0;
        rows.forEach(r => {
            const ok = (currentCategory === 'all' || r.category === currentCategory) &&
                r.text.includes(keyword);
            r.el.style.display = ok ? '' : 'none';
            if (ok) visible++;
        });
        if (visible === 0) showMessage(rows.length === 0 ? '등록된 자료가 없습니다.' : '검색 조건에 일치하는 자료가 없습니다.');
        else emptyEl.style.display = 'none';
    }

    async function init() {
        let data;
        try {
            const res = await fetch('data/posts.json', { cache: 'no-cache' });
            if (!res.ok) throw new Error(res.status);
            data = await res.json();
        } catch (e) {
            showMessage('목록(data/posts.json)을 불러오지 못했습니다.');
            return;
        }

        categories = data.categories || {};
        const wantListed = mode === 'public';
        // 등록일 최신순 (같은 날짜는 posts.json 에 적은 순서 유지)
        const posts = (data.posts || [])
            .filter(p => (p.listed !== false) === wantListed)
            .sort((a, b) => String(b.date || '').localeCompare(String(a.date || '')));

        const used = new Set();
        posts.forEach((post, i) => {
            used.add(post.category);
            const tr = buildRow(post, posts.length - i);
            listEl.appendChild(tr);
            rows.push({ el: tr, category: post.category, text: tr.textContent.toLowerCase() });
        });

        buildFilters(used);
        searchEl.addEventListener('input', applyFilter);
        // 행의 빈 곳을 눌러도 이동 (제목은 진짜 링크라서 새 탭 열기, 링크 복사도 가능)
        listEl.addEventListener('click', e => {
            if (e.target.closest('a')) return;
            const tr = e.target.closest('tr');
            if (tr && tr.dataset.href) location.href = tr.dataset.href;
        });
        applyFilter();
    }

    init();
})();
