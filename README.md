# 유틸리티 자료실

필요에 따라 만들어 사용하는 프로그램과 웹 도구 모음입니다.

* **웹사이트 바로가기:** [https://rest8824.github.io](https://rest8824.github.io)

## 폴더 구조

```
index.html          메인 (공개 목록)
page.html           숨김 페이지 모음 (주소를 직접 입력해서 접속)
data/posts.json     목록 데이터 (글 추가/수정은 여기서)
assets/             목록 화면 공용 css, js
programs/<이름>/    C++ 프로그램, 게임 소개 페이지
    <이름>.html     (폴더명과 같은 이름의 html)
    downloads/      사이트에서 내려받게 할 zip
    source/         cpp 소스 백업 (페이지에 링크 안 검)
web/<이름>/         브라우저에서 바로 쓰는 웹 도구
```

## 규칙

* 폴더명, 파일명은 소문자 + 하이픈 (예: `screen-magnifier`)
* 폴더명만 보고 무엇인지 알 수 있는 이름으로 짓기
* 각 페이지 맨 위 주석(`<!-- 경로: ... -->`)으로 소스 보기에서도 어느 페이지인지 확인 가능

## posts.json 항목

| 항목 | 설명 |
|---|---|
| title | 제목 |
| path | html 파일 경로 (예: `programs/screen-magnifier/screen-magnifier.html`) |
| category | `prog`(프로그램), `game`(게임), `web`(웹도구), `dev`(개발/코드), `exam`(시험/학습) |
| date | 등록일 (`2026-12-09`) — 최신순으로 자동 정렬, 번호 자동 부여 |
| desc | 한 줄 설명 |
| listed | `true` 메인에 표시 / `false` 메인에는 안 나오고 `page.html` 에만 표시 |

새 분류가 필요하면 `categories` 에 추가하고, 배지 색은 `assets/css/board.css` 의 `.badge-분류키` 로 지정합니다.

## 새 프로그램 올리는 순서

1. 기존 `programs/` 폴더 하나를 복사해 새 이름(하이픈 소문자)으로 바꾸고, 안의 html 파일 이름도 폴더명과 같게 바꾼 뒤 내용 수정
2. zip 은 `downloads/` 에, cpp 소스는 `source/` 에 넣기 (zip 이름은 html 안의 다운로드 링크와 맞추기)
3. `data/posts.json` 에 항목 한 줄 추가
