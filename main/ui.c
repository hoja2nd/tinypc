#include "ui.h"

#include <string.h>
#include "board.h"
#include "display.h"

static ui_language_t language;

ui_language_t ui_language(void)
{
    return language;
}

void ui_set_language(ui_language_t next)
{
    language = next;
}

const char *ui_tr(const char *text)
{
    static const struct { const char *english, *korean; } names[] = {
        {"Input Method", "입력 방식"}, {"Binary Selection", "이진 선택"}, {"Morse Code", "모스 부호"},
        {"Binary", "이진 선택"}, {"Morse", "모스"}, {"Submit", "입력 완료"}, {"Continue", "계속 입력"},
        {"Symbols", "특수문자"}, {"Back", "뒤로"}, {"Confirm letter first", "문자 먼저 확정"},
        {"Invalid code", "올바르지 않은 부호"}, {"Code is full", "부호 길이 초과"},
        {"Tap left/right  Dot/dash", "좌우 짧게  점 / 선"}, {"Hold left  Confirm letter", "왼쪽 길게  문자 확정"},
        {"Hold right  Delete", "오른쪽 길게  삭제"}, {"Tap both  Space", "양쪽 짧게  공백"},
        {"Hold both  Input menu", "양쪽 길게  입력 메뉴"}, {"No automatic confirmation", "자동 확정 없음"},
        {"Confirm before Submit", "제출 전 문자 확정"}, {"Symbols  All punctuation", "특수문자  기호 선택"},
        {"Back  Leave editor", "뒤로  입력 화면 종료"},
        {"Weather", "날씨"}, {"Current Weather", "현재 날씨"}, {"Hourly Forecast", "시간별 예보"},
        {"Weekly Forecast", "주간 예보"}, {"Change Location", "지역 변경"}, {"Search city", "도시 검색"},
        {"Current  Tap for menu", "현재 날씨  짧게 메뉴"},
        {"Forecast  Tap to page", "예보  짧게 페이지 이동"}, {"Hold both  Exit weather", "양쪽 길게  날씨 종료"},
        {"Updating", "갱신 중"}, {"Stale", "오래됨"},
        {"No forecast", "예보 없음"}, {"No results", "검색 결과 없음"}, {"Failed", "갱신 실패"},
        {"Save error", "저장 실패"},
        {"Clear", "맑음"}, {"Cloudy", "흐림"}, {"Some clouds", "구름 조금"}, {"Fog", "안개"},
        {"Rain", "비"}, {"Snow", "눈"}, {"Thunderstorm", "뇌우"}, {"Drizzle", "이슬비"},
        {"Searching", "검색 중"}, {"Search failed", "검색 실패"}, {"Time sync", "시각 동기화"},
        {"City name is full", "도시 이름 길이 초과"}, {"Enter a city", "도시 이름 입력"},
#ifdef CONFIG_TINYPC_DOOM
        {"Tap left/right  Turn 45 deg", "좌우 짧게  45도 회전"}, {"Left 300 ms  Walk", "왼쪽 300 ms  전진"},
        {"Right 300 ms  Fire", "오른쪽 300 ms  사격"}, {"Tap both  Pause", "양쪽 짧게  일시정지"},
        {"Both 500 ms  Next weapon", "양쪽 500 ms  무기 변경"}, {"Face doors to open", "문 앞에서 자동 열기"},
        {"Face switches to use", "스위치 앞에서 작동"}, {"Face exits straight on", "출구는 정면으로 접근"},
        {"Hold after death  Retry", "사망 후 길게  재시작"}, {"Resume", "계속하기"}, {"Exit", "나가기"},
        {"Episode complete", "에피소드 완료"}, {"Game data unavailable", "게임 데이터 확인 필요"},
        {"Game stopped", "게임 실행 중단"}, {"Paused", "일시정지"},
#endif
        {"Settings", "설정"}, {"System info", "시스템 정보"}, {"Brightness", "밝기"},
        {"Screen timeout", "화면 꺼짐"}, {"Controls", "조작법"}, {"Language", "언어"},
        {"Saved", "저장됨"}, {"Could not save", "저장 실패"}, {"Off", "끔"},
        {"Navigation", "메뉴 이동"}, {"Home and power", "홈과 전원"}, {"Text input", "문자 입력"},
        {"Finish text", "입력 완료"}, {"Tap left  Down / next", "왼쪽 짧게  아래"},
        {"Tap right  Up / previous", "오른쪽 짧게  위"}, {"Hold either  Open / select", "한쪽 길게  선택"},
        {"Tap both  Back", "양쪽 짧게  뒤로"}, {"Tap both  Screen off", "양쪽 짧게  화면 끄기"},
        {"Any button  Screen on", "한쪽 누르면 화면 켜기"}, {"Hold both 1.4 s  Power off", "양쪽 길게  전원 끄기"},
        {"Release both for deep sleep", "양쪽 떼면 딥슬립"}, {"Right button  Wake", "오른쪽 눌러 깨우기"},
        {"Tap left/right  Pick group", "좌우 짧게  후보 선택"}, {"Hold left  Undo / delete", "왼쪽 길게  삭제"},
        {"Hold right  Space", "오른쪽 길게  공백"}, {"Tap both  Back; keeps draft", "양쪽 짧게  초안 유지"},
        {"Hold both  Input modes", "양쪽 길게  입력 모드"}, {"Start at the full group", "전체 후보에서"},
        {"Hold left 1.4 s  Finish", "왼쪽 1.4초  완료"}, {"Release early  Delete", "먼저 떼면 삭제"},
        {"Hold either to select a mode", "한쪽 길게  모드 선택"}, {"Tap left/right  Adjust", "좌우 짧게  조정"},
        {"Hold either  Save", "한쪽 길게  저장"}, {"Tap both  Cancel edit", "양쪽 짧게  취소"},
        {"Hold both  Return home", "양쪽 길게  홈"}, {"Tap left/right  Move focus", "좌우 짧게  칸 선택"},
        {"Hold either  Confirm", "한쪽 길게  확정"}, {"Tap both  Back one step", "양쪽 짧게  한 단계 뒤"},
        {"Hold both  Leave chess", "양쪽 길게  체스 종료"}, {"Tap left/right  Change tab", "좌우 짧게  탭 이동"},
        {"Hold either  Start duel", "한쪽 길게  대련 시작"}, {"Left button  Fire", "왼쪽 버튼  발사"},
        {"Both buttons  Back", "양쪽 버튼  뒤로"}, {"Search  Address or words", "검색  주소 또는 검색어"},
        {"Hold either  Page actions", "한쪽 길게  페이지 메뉴"}, {"Tap left/right  Turn page", "좌우 짧게  페이지 넘김"},
        {"Right  Read older", "오른쪽  이전 메시지"}, {"Left  Scroll down", "왼쪽  아래로 이동"},
        {"Left at bottom  Type", "맨 아래 왼쪽  입력"}, {"Hold both in chat  Retry", "대화 중 양쪽 길게  재시도"},
        {"Games", "게임"}, {"Chess", "체스"}, {"Quickdraw", "퀵드로우"}, {"Web", "웹"}, {"Search", "검색"}, {"Presets", "프리셋"},
        {"Suggestions", "자동완성"}, {"Edit", "편집"}, {"Edit presets", "프리셋 편집"}, {"Edit site", "사이트 편집"},
        {"Site name", "사이트 이름"}, {"Site URL", "사이트 주소"}, {"Move site", "순서 변경"}, {"Delete site", "사이트 삭제"},
        {"Loading", "불러오는 중"}, {"Page", "페이지"}, {"Page actions", "페이지 메뉴"}, {"Page links", "페이지 링크"},
        {"Search results", "검색 결과"}, {"Unsent search", "검색 초안"}, {"Rename", "이름 변경"}, {"Edit URL", "주소 수정"},
        {"Move", "이동"}, {"Delete", "삭제"}, {"Reading view", "읽기 모드"}, {"Refresh", "새로고침"},
        {"Save to Presets", "프리셋에 저장"}, {"Show page title", "페이지 제목 표시"}, {"Keep site", "유지"},
        {"Keep draft", "초안 유지"}, {"Discard draft", "초안 삭제"}, {"Add site", "사이트 추가"},
        {"Open typed address", "입력한 주소 열기"}, {"Search typed words", "입력한 단어 검색"},
        {"Continue typing", "계속 입력"}, {"No entries", "항목 없음"}, {"No readable text", "표시할 본문 없음"},
        {"Page excerpt", "본문 일부"}, {"Image", "이미지"}, {"Wikipedia", "위키백과"},
        {"Search Wikipedia", "위키백과 검색"}, {"Search DuckDuckGo", "덕덕고 검색"}, {"Read page", "페이지 읽기"},
        {"Check the search text", "검색어를 확인하세요"}, {"Check the address or search", "주소나 검색어 확인"},
        {"Use a URL, domain or IP", "주소나 IP를 입력하세요"}, {"Enter a site name", "사이트 이름 입력"},
        {"Preset storage unavailable", "프리셋 저장소 사용 불가"}, {"Presets could not be saved", "프리셋 저장 실패"},
        {"Presets is full", "프리셋 한도 초과"}, {"Address could not be saved", "주소 기록 실패"},
        {"Previous request is closing", "이전 요청 종료 중"}, {"Out of memory", "메모리 부족"},
        {"Connect to Wi-Fi first", "Wi-Fi에 먼저 연결하세요"}, {"No search results", "검색 결과 없음"},
        {"HTTP connection failed", "HTTP 연결 실패"}, {"TLS connection failed", "HTTPS 연결 실패"},
        {"Request timed out or cancelled", "요청 시간 초과 또는 취소"}, {"Waiting for time sync for HTTPS", "HTTPS 시각 동기화 대기"},
        {"HTTPS certificate validation failed", "HTTPS 인증서 확인 실패"}, {"Link type unsupported", "지원하지 않는 링크"},
        {"Lowercase", "영문 소문자"}, {"Uppercase", "영문 대문자"}, {"Numbers and symbols", "숫자와 기호"},
        {"Delete pending", "삭제 대기"}, {"Text is full", "입력 한도 초과"}, {"Connected", "연결됨"}, {"Offline", "오프라인"},
        {"Not connected", "연결 안 됨"}, {"Connecting...", "연결 중"}, {"Disconnected", "연결 끊김"},
        {"Searching LAN...", "주변 기기 찾는 중"}, {"Wi-Fi disconnected", "Wi-Fi 연결 끊김"},
        {"EasyMsg unavailable", "EasyMsg 사용 불가"}, {"EasyMsg busy", "EasyMsg 처리 중"},
        {"No messages", "메시지 없음"}, {"Message continues", "메시지 이어짐"},
        {"Received", "받음"}, {"Pending", "대기"}, {"Delivered", "전달됨"}, {"Sent", "보냄"},
        {"Reject", "거절"}, {"Codes match", "코드 일치"}, {"Messages", "메시지"}, {"Delete device", "기기 삭제"},
        {"Keep device", "기기 유지"}, {"Delete this device?", "이 기기를 삭제할까요?"},
        {"Keep editing", "계속 편집"}, {"Discard", "삭제"}, {"Discard unsent draft?", "초안을 삭제할까요?"},
        {"Could not queue message", "메시지 대기 실패"}, {"Queueing message...", "메시지 등록 중"},
        {"Message is empty", "빈 메시지"}, {"Message is full", "메시지 한도 초과"}, {"Message received", "메시지를 받음"},
        {"Device registered", "기기 등록 완료"}, {"Device deleted", "기기 삭제 완료"}, {"Pairing cancelled", "등록 취소"},
        {"Pairing expired", "등록 시간 초과"}, {"Could not delete device", "기기 삭제 실패"},
        {"Scan nearby", "주변 Wi-Fi 검색"}, {"Saved networks", "저장된 네트워크"}, {"Retry connection", "연결 재시도"},
        {"Turn Wi-Fi on", "Wi-Fi 켜기"}, {"Turn Wi-Fi off", "Wi-Fi 끄기"}, {"Nearby Wi-Fi", "주변 Wi-Fi"},
        {"Saved Wi-Fi", "저장된 Wi-Fi"}, {"Wi-Fi password", "Wi-Fi 비밀번호"}, {"Connect", "연결"},
        {"Enter new password", "새 비밀번호 입력"}, {"Forget network", "네트워크 삭제"},
        {"Forget this network", "이 네트워크 삭제"}, {"Cancel", "취소"}, {"Password draft", "비밀번호 초안"},
        {"No saved networks", "저장된 네트워크 없음"}, {"Scanning 2.4 GHz...", "2.4 GHz 검색 중"},
        {"No networks found", "네트워크 없음"}, {"Password is full", "비밀번호 한도 초과"},
        {"Authentication failed", "인증 실패"}, {"Authentication timed out", "인증 응답 시간 초과"}, {"Wi-Fi is off", "Wi-Fi 꺼짐"},
        {"Turn Wi-Fi on first", "Wi-Fi를 먼저 켜세요"}, {"Wi-Fi busy or unavailable", "Wi-Fi 사용 불가"},
        {"Security mode not supported", "지원하지 않는 보안 방식"}, {"Files unavailable", "저장소 사용 불가"},
        {"Resume saved game", "저장된 대국 이어하기"}, {"New vs CPU - easy", "CPU 대국 쉬움"},
        {"New vs CPU - normal", "CPU 대국 보통"}, {"New local game", "새 2인 대국"},
        {"Checkmate", "체크메이트"}, {"Stalemate", "스테일메이트"}, {"Black wins", "흑 승리"}, {"White wins", "백 승리"},
        {"Draw", "무승부"}, {"Material", "기물 부족"}, {"White turn", "백 차례"}, {"Black turn", "흑 차례"},
        {"Check", "체크"}, {"CPU thinking", "CPU 계산 중"}, {"CPU Easy", "CPU 쉬움"}, {"CPU Normal", "CPU 보통"},
        {"Local 2P", "2인 대국"}, {"Queen", "퀸"}, {"Rook", "룩"}, {"Bishop", "비숍"}, {"Knight", "나이트"},
        {"Save unavailable", "저장 실패"}, {"No valid saved game", "저장된 대국 없음"}, {"Low memory", "메모리 부족"},
        {"Duel", "대련"}, {"Stats", "기록"}, {"Book", "도감"}, {"Streak record", "연승 기록"},
        {"Rare opponents", "희귀 상대 도감"}, {"Last Bell", "마지막 종소리"}, {"False start", "조기 발사"},
        {"Victory", "승리"}, {"Defeat", "패배"}, {"Record save failed", "기록 저장 오류"},
        {"Timing unavailable", "타이머 사용 불가"}, {"Rookie", "풋내기"}, {"Drifter", "떠돌이"},
        {"Veteran", "베테랑"}, {"Bellkeeper", "검은 종지기"}, {"Dusk Rose", "황혼의 장미"},
        {"Sand Ghost", "모래의 유령"}, {"Flash Outlaw", "찰나의 무법자"}, {"Sharpshooter", "명사수"},
        {"Duel Master", "결투의 달인"}, {"Legend", "전설"},
    };
    if (!text || !*text) {
        return text;
    }
    bool korean_source = (unsigned char)text[0] >= 0x80;
    if (korean_source == (language == UI_KOREAN)) {
        return text;
    }
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        const char *from = korean_source ? names[i].korean : names[i].english;
        if (!strcmp(text, from)) {
            return korean_source ? names[i].english : names[i].korean;
        }
    }
    return text;
}

void ui_clear(void)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, UI_BG));
}

void ui_title(const char *text)
{
    ui_title_text(ui_tr(text));
}

void ui_title_text(const char *text)
{
    for (const unsigned char *byte = (const unsigned char *)text; *byte; ++byte) {
        if (*byte >= 0x80) {
            ui_line(UI_MARGIN, 4, BOARD_LCD_WIDTH - 2 * UI_MARGIN, text, UI_TEXT, UI_BG);
            return;
        }
    }
    ESP_ERROR_CHECK(display_text_scaled(UI_MARGIN, 4, text, 2, UI_TEXT, UI_BG));
}

void ui_line(int x, int y, int width, const char *text, uint16_t ink, uint16_t background)
{
    ESP_ERROR_CHECK(display_ui_line(x, y, width, &text, ink, background));
}

void ui_row(int x, int y, int width, int height, const char *text, bool selected)
{
    uint16_t background = selected ? UI_SELECTED : UI_BG;
    ESP_ERROR_CHECK(display_fill(x, y, width, height, background));
    if (text) {
        ui_line(x + 7, y + (height - 16) / 2, width - 14, text, UI_TEXT, background);
    }
}
