// Activate the DLL manifest for dialogs created inside IE's existing process.
#define ISOLATION_AWARE_ENABLED 1
#include "Frame.h"
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <DeleteBrowsingHistory.h>
#include <shlguid.h>
#include <comdef.h>
#include <commctrl.h>
#include <prsht.h>
#include <commdlg.h>
#include <algorithm>
#include <shellapi.h>
#include <shlobj.h>
#pragma comment(lib, "comdlg32.lib")

Wide JadePrimaryProfile();
INT_PTR CALLBACK JadePrivacyPage(HWND, UINT, WPARAM, LPARAM);
INT_PTR CALLBACK JadeDiagnosticsPage(HWND, UINT, WPARAM, LPARAM);
INT_PTR CALLBACK JadePerformancePage(HWND, UINT, WPARAM, LPARAM);
bool JadeCopyReport(HWND dialog);
HRESULT ClearJadeBrowsingHistory(DWORD flags);
void JadeAskEngines(LONG what);
extern const CLSID CLSID_JadeOptions =
    {0xb4c840df,0xc026,0x4a72,{0x9b,0xcd,0x85,0x66,0x8b,0xf2,0x41,0x16}};

namespace
{
    const wchar_t settings[] = L"Software\\AppDataLow\\Software\\Jade";
    const wchar_t* const lists[] = {L"NativeDomains", L"CatDomains", L"CatPages", L"MobileDomains"};
    const wchar_t defaults[] = L"*.legacyupdate.net\r\nsidebar.exe";
    struct DialogState
    {
        Wide lines[4];
        int selected;
        LANGID language;
    };

    LANGID OptionsLanguage()
    {
        Wide tag = UserUiCulture();
        tag.resize(tag.find(L'-') == Wide::npos ? tag.size() : tag.find(L'-'));
        if (tag == L"it") return MAKELANGID(LANG_ITALIAN, SUBLANG_ITALIAN);
        return MAKELANGID(tag == L"pl" ? LANG_POLISH : tag == L"de" ? LANG_GERMAN :
            tag == L"ru" ? LANG_RUSSIAN : LANG_ENGLISH, SUBLANG_DEFAULT);
    }

    Wide Label(LANGID language, UINT id)
    {
        const HMODULE module = _AtlBaseModule.GetModuleInstance();
        HRSRC res = FindResourceExW(module, RT_STRING, MAKEINTRESOURCEW(id / 16 + 1), language);
        if (!res) return Wide();
        HGLOBAL data = LoadResource(module, res);
        const wchar_t* entry = static_cast<const wchar_t*>(LockResource(data));
        if (!entry) return Wide();
        for (unsigned i = 0; i < id % 16; ++i) entry += *entry + 1;
        return Wide(entry + 1, *entry);
    }

    Wide ChromiumLabel(const char* key)
    {
        const HMODULE module = _AtlBaseModule.GetModuleInstance();
        HRSRC res = FindResourceW(module,MAKEINTRESOURCEW(540),RT_RCDATA);
        if (!res) return Wide();
        HGLOBAL data = LoadResource(module,res);
        const char* text = data ? static_cast<const char*>(LockResource(data)) : NULL;
        if (!text) return Wide();
        const std::string source("\n"+std::string(text,SizeofResource(module,res)));
        std::string tag=EncodeUtf8(UserUiCulture());
        std::vector<std::string> languages(1,tag);
        for (size_t end; (end=tag.rfind('-'))!=tag.npos;) languages.push_back(tag=tag.substr(0,end));
        // Chromium names these two languages differently from Windows.
        if (tag=="he") languages.push_back("iw");
        if (tag=="nb" || tag=="nn") languages.push_back("no");
        languages.push_back("en-US");
        for (const auto& language : languages)
        {
            const std::string prefix="\n"+language+"\t"+key+"\t";
            const size_t start=source.find(prefix);
            if (start==source.npos) continue;
            const size_t pos=start+prefix.size();
            Wide label;
            if (DecodeUtf8(source.substr(pos,source.find('\n',pos)-pos),label)) return label;
        }
        return Wide();
    }

    void FillCombo(HWND dialog, int id, UINT first, unsigned count, int selected, LANGID language)
    {
        for (unsigned i = 0; i < count; ++i)
        {
            Wide text;
            if (first+i == 608 || first+i == 609) text=ChromiumLabel(i ? "Dark" : "Light");
            if (text.empty()) text=Label(language, first+i);
            SendDlgItemMessageW(dialog,id,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(text.c_str()));
        }
        SendDlgItemMessageW(dialog, id, CB_SETCURSEL, selected, 0);
    }

    void Capture(HWND dialog, DialogState& state)
    {
        HWND field = GetDlgItem(dialog, 522);
        std::vector<wchar_t> text(GetWindowTextLengthW(field) + 1);
        GetWindowTextW(field, &text[0], static_cast<int>(text.size()));
        state.lines[state.selected] = &text[0];
    }
}

Wide JadeChromiumLabel(const char* key) { return ChromiumLabel(key); }
Wide JadeOptionTextEnglish(UINT id) { return Label(MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT), id); }
Wide JadeOptionText(UINT id)
{
    const Wide text = Label(OptionsLanguage(), id);
    return text.empty() ? JadeOptionTextEnglish(id) : text;
}

bool PromptJadeSafeMode(HWND owner)
{
    struct Message { LANGID language; const wchar_t* title; const wchar_t* body; };
    static const Message messages[] = {
        {LANG_ENGLISH, L"Jade Safe Mode",
            L"Vega crashed during the previous session.\n\nWould you like to start Jade in Safe Mode? (Uses SwiftShader software rendering for this session.)"},
        {LANG_POLISH, L"Tryb awaryjny Jade",
            L"Vega uleg\u0142a awarii podczas poprzedniej sesji.\n\nCzy uruchomi\u0107 Jade w trybie awaryjnym? (U\u017cywa renderowania programowego SwiftShader na t\u0119 sesj\u0119.)"},
        {LANG_GERMAN, L"Jade Abgesicherter Modus",
            L"Vega ist w\u00e4hrend der vorherigen Sitzung abgest\u00fcrzt.\n\nM\u00f6chten Sie Jade im abgesicherten Modus starten? (Verwendet SwiftShader-Software-Rendering f\u00fcr diese Sitzung.)"},
        {LANG_ITALIAN, L"Modalit\u00e0 provvisoria di Jade",
            L"Vega si \u00e8 arrestato durante la sessione precedente.\n\nAvviare Jade in modalit\u00e0 provvisoria? Per questa sessione verr\u00e0 usato il rendering software."},
        {LANG_RUSSIAN, L"\u0411\u0435\u0437\u043e\u043f\u0430\u0441\u043d\u044b\u0439 \u0440\u0435\u0436\u0438\u043c Jade",
            L"\u0420\u0430\u0431\u043e\u0442\u0430 Vega \u0430\u0432\u0430\u0440\u0438\u0439\u043d\u043e \u0437\u0430\u0432\u0435\u0440\u0448\u0438\u043b\u0430\u0441\u044c \u0432 \u043f\u0440\u0435\u0434\u044b\u0434\u0443\u0449\u0435\u043c \u0441\u0435\u0430\u043d\u0441\u0435.\n\n\u0417\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c Jade \u0432 \u0431\u0435\u0437\u043e\u043f\u0430\u0441\u043d\u043e\u043c \u0440\u0435\u0436\u0438\u043c\u0435? (\u0418\u0441\u043f\u043e\u043b\u044c\u0437\u0443\u0435\u0442\u0441\u044f \u043f\u0440\u043e\u0433\u0440\u0430\u043c\u043c\u043d\u044b\u0439 \u0440\u0435\u043d\u0434\u0435\u0440\u0438\u043d\u0433 SwiftShader \u043d\u0430 \u044d\u0442\u043e\u0442 \u0441\u0435\u0430\u043d\u0441.)"},
    };
    const LANGID language = PRIMARYLANGID(OptionsLanguage());
    const Message* prompt = &messages[0];
    for (const auto& message : messages)
        if (message.language == language) prompt = &message;
    return MessageBoxW(owner, prompt->body, prompt->title,
        MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES;
}

Wide JadeUiText(const Wide& source)
{
    struct Message { const wchar_t *en, *pl, *de, *ru, *it; };
    static const Message messages[] = {
        {L"%ORIGIN% wants to open a pop-up window.", L"%ORIGIN% chce otworzy\u0107 wyskakuj\u0105ce okno.", L"%ORIGIN% m\u00f6chte ein Pop-up-Fenster \u00f6ffnen.", L"%ORIGIN% \u0445\u043e\u0447\u0435\u0442 \u043e\u0442\u043a\u0440\u044b\u0442\u044c \u0432\u0441\u043f\u043b\u044b\u0432\u0430\u044e\u0449\u0435\u0435 \u043e\u043a\u043d\u043e.", L"%ORIGIN% vuole aprire una finestra popup."},
        {L"Allow once", L"Zezw\u00f3l raz", L"Einmal zulassen", L"\u0420\u0430\u0437\u0440\u0435\u0448\u0438\u0442\u044c \u043e\u0434\u0438\u043d \u0440\u0430\u0437", L"Consenti una volta"},
        {L"Always allow", L"Zawsze zezwalaj", L"Immer zulassen", L"\u0412\u0441\u0435\u0433\u0434\u0430 \u0440\u0430\u0437\u0440\u0435\u0448\u0430\u0442\u044c", L"Consenti sempre"},
        {L"Reject", L"Odrzu\u0107", L"Ablehnen", L"\u041e\u0442\u043a\u043b\u043e\u043d\u0438\u0442\u044c", L"Rifiuta"},
        {L"Jade Options", L"Opcje Jade", L"Jade-Optionen", L"\u041f\u0430\u0440\u0430\u043c\u0435\u0442\u0440\u044b Jade", L"Opzioni di Jade"},
        {L"Jade closed this page to clear browsing data. Press F5 to reopen it.", L"Jade zamkn\u0119\u0142a stron\u0119, aby wyczy\u015bci\u0107 dane przegl\u0105dania. Naci\u015bnij F5, aby otworzy\u0107 j\u0105 ponownie.", L"Jade hat diese Seite zum L\u00f6schen der Browserdaten geschlossen. Dr\u00fccken Sie F5, um sie erneut zu \u00f6ffnen.", L"Jade \u0437\u0430\u043a\u0440\u044b\u043b\u0430 \u0441\u0442\u0440\u0430\u043d\u0438\u0446\u0443 \u0434\u043b\u044f \u043e\u0447\u0438\u0441\u0442\u043a\u0438 \u0434\u0430\u043d\u043d\u044b\u0445 \u0431\u0440\u0430\u0443\u0437\u0435\u0440\u0430. \u041d\u0430\u0436\u043c\u0438\u0442\u0435 F5, \u0447\u0442\u043e\u0431\u044b \u043e\u0442\u043a\u0440\u044b\u0442\u044c \u0435\u0451 \u0441\u043d\u043e\u0432\u0430.", L"Jade ha chiuso questa pagina per cancellare i dati di navigazione. Premi F5 per riaprirla."},
        {L"Could not start the browser window monitor.", L"Nie uda\u0142o si\u0119 uruchomi\u0107 monitora okna przegl\u0105darki.", L"Die \u00dcberwachung des Browserfensters konnte nicht gestartet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u043d\u0430\u0447\u0430\u0442\u044c \u043e\u0442\u0441\u043b\u0435\u0436\u0438\u0432\u0430\u043d\u0438\u0435 \u043e\u043a\u043d\u0430 \u0431\u0440\u0430\u0443\u0437\u0435\u0440\u0430.", L"Impossibile avviare il monitoraggio della finestra del browser."},
        {L"The Jade engine was not found in this installation.", L"W tej instalacji brakuje silnika Jade.", L"Das Browsermodul dieser Jade-Installation fehlt.", L"\u0412 \u044d\u0442\u043e\u0439 \u0443\u0441\u0442\u0430\u043d\u043e\u0432\u043a\u0435 \u043e\u0442\u0441\u0443\u0442\u0441\u0442\u0432\u0443\u0435\u0442 \u0434\u0432\u0438\u0436\u043e\u043a Jade.", L"Il motore di Jade non \u00e8 presente in questa installazione."},
        {L"Could not create or access the Jade profile.", L"Nie mo\u017cna utworzy\u0107 lub otworzy\u0107 profilu Jade.", L"Das Jade-Profil konnte nicht erstellt oder ge\u00f6ffnet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u0438\u043b\u0438 \u043e\u0442\u043a\u0440\u044b\u0442\u044c \u043f\u0440\u043e\u0444\u0438\u043b\u044c Jade.", L"Impossibile creare il profilo di Jade o accedervi."},
        {L"Could not create the temporary InPrivate profile. Jade did not open the page.", L"Nie mo\u017cna utworzy\u0107 tymczasowego profilu InPrivate. Jade nie otworzy\u0142a strony.", L"Das tempor\u00e4re InPrivate-Profil konnte nicht erstellt werden. Jade hat die Seite nicht ge\u00f6ffnet.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u0432\u0440\u0435\u043c\u0435\u043d\u043d\u044b\u0439 \u043f\u0440\u043e\u0444\u0438\u043b\u044c InPrivate. \u0421\u0442\u0440\u0430\u043d\u0438\u0446\u0430 \u043d\u0435 \u043e\u0442\u043a\u0440\u044b\u0442\u0430.", L"Impossibile creare il profilo InPrivate temporaneo. Jade non ha aperto la pagina."},
        {L"Could not start the Jade profile timer.", L"Nie mo\u017cna rozpocz\u0105\u0107 oczekiwania na profil Jade.", L"Der Zeitgeber f\u00fcr das Jade-Profil konnte nicht gestartet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0437\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c \u0442\u0430\u0439\u043c\u0435\u0440 \u043e\u0436\u0438\u0434\u0430\u043d\u0438\u044f \u043f\u0440\u043e\u0444\u0438\u043b\u044f Jade.", L"Impossibile avviare il timer del profilo di Jade."},
        {L"Could not secure or lock a persistent Vega profile.", L"Nie mo\u017cna zabezpieczy\u0107 lub zablokowa\u0107 profilu Vega.", L"Das Vega-Profil konnte nicht gesch\u00fctzt oder gesperrt werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0437\u0430\u0449\u0438\u0442\u0438\u0442\u044c \u0438\u043b\u0438 \u0437\u0430\u0431\u043b\u043e\u043a\u0438\u0440\u043e\u0432\u0430\u0442\u044c \u043f\u0440\u043e\u0444\u0438\u043b\u044c Vega.", L"Impossibile proteggere o bloccare un profilo permanente di Vega."},
        {L"Could not create a browser session identifier.", L"Nie mo\u017cna utworzy\u0107 identyfikatora sesji.", L"Die Sitzungskennung konnte nicht erstellt werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u0438\u0434\u0435\u043d\u0442\u0438\u0444\u0438\u043a\u0430\u0442\u043e\u0440 \u0441\u0435\u0430\u043d\u0441\u0430.", L"Impossibile creare un identificatore di sessione del browser."},
        {L"Could not create the Vega pipe.", L"Nie mo\u017cna utworzy\u0107 kana\u0142u komunikacji z Vega.", L"Der Kommunikationskanal zu Vega konnte nicht erstellt werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u043a\u0430\u043d\u0430\u043b \u0441\u0432\u044f\u0437\u0438 \u0441 Vega.", L"Impossibile creare il canale di comunicazione con Vega."},
        {L"Could not create a Vega process job.", L"Nie mo\u017cna utworzy\u0107 grupy proces\u00f3w Vega.", L"Die Vega-Prozessgruppe konnte nicht erstellt werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0437\u0434\u0430\u0442\u044c \u0433\u0440\u0443\u043f\u043f\u0443 \u043f\u0440\u043e\u0446\u0435\u0441\u0441\u043e\u0432 Vega.", L"Impossibile creare il gruppo di processi di Vega."},
        {L"Could not start the browser job watchdog.", L"Nie mo\u017cna uruchomi\u0107 nadzoru nad procesami przegl\u0105darki.", L"Die Prozess\u00fcberwachung konnte nicht gestartet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0437\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c \u043c\u043e\u043d\u0438\u0442\u043e\u0440 \u043f\u0440\u043e\u0446\u0435\u0441\u0441\u043e\u0432 \u0431\u0440\u0430\u0443\u0437\u0435\u0440\u0430.", L"Impossibile avviare il monitoraggio dei processi del browser."},
        {L"The browser job watchdog did not initialize.", L"Nie uda\u0142o si\u0119 zainicjowa\u0107 nadzoru nad procesami przegl\u0105darki.", L"Die Prozess\u00fcberwachung konnte nicht initialisiert werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0438\u043d\u0438\u0446\u0438\u0430\u043b\u0438\u0437\u0438\u0440\u043e\u0432\u0430\u0442\u044c \u043c\u043e\u043d\u0438\u0442\u043e\u0440 \u043f\u0440\u043e\u0446\u0435\u0441\u0441\u043e\u0432 \u0431\u0440\u0430\u0443\u0437\u0435\u0440\u0430.", L"Impossibile inizializzare il monitoraggio dei processi del browser."},
        {L"Could not launch Vega in a process job.", L"Nie mo\u017cna uruchomi\u0107 Vega w grupie proces\u00f3w.", L"Vega konnte nicht in der Prozessgruppe gestartet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0437\u0430\u043f\u0443\u0441\u0442\u0438\u0442\u044c Vega \u0432 \u0433\u0440\u0443\u043f\u043f\u0435 \u043f\u0440\u043e\u0446\u0435\u0441\u0441\u043e\u0432.", L"Impossibile avviare Vega in un gruppo di processi."},
        {L"Jade could not claim this page's navigation ticket.", L"Jade nie mog\u0142a odebra\u0107 biletu nawigacji tej strony.", L"Jade konnte das Navigationsticket dieser Seite nicht \u00fcbernehmen.", L"Jade \u043d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u043f\u043e\u043b\u0443\u0447\u0438\u0442\u044c \u043c\u0430\u0440\u043a\u0435\u0440 \u043f\u0435\u0440\u0435\u0445\u043e\u0434\u0430 \u0434\u043b\u044f \u044d\u0442\u043e\u0439 \u0441\u0442\u0440\u0430\u043d\u0438\u0446\u044b.", L"Jade non ha potuto acquisire il ticket di navigazione per questa pagina."},
        {L"Vega exited or its embedded window closed.", L"Vega zako\u0144czy\u0142a dzia\u0142anie lub jej okno zosta\u0142o zamkni\u0119te.", L"Vega wurde beendet oder das eingebettete Fenster wurde geschlossen.", L"\u0420\u0430\u0431\u043e\u0442\u0430 Vega \u0437\u0430\u0432\u0435\u0440\u0448\u0435\u043d\u0430 \u0438\u043b\u0438 \u0432\u0441\u0442\u0440\u043e\u0435\u043d\u043d\u043e\u0435 \u043e\u043a\u043d\u043e \u0437\u0430\u043a\u0440\u044b\u0442\u043e.", L"Vega \u00e8 stato chiuso oppure la sua finestra incorporata \u00e8 stata chiusa."},
        {L"Could not embed a Vega window from this launch.", L"Nie mo\u017cna osadzi\u0107 okna uruchomionego procesu Vega.", L"Das gestartete Vega-Fenster konnte nicht eingebettet werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0432\u0441\u0442\u0440\u043e\u0438\u0442\u044c \u043e\u043a\u043d\u043e \u0437\u0430\u043f\u0443\u0449\u0435\u043d\u043d\u043e\u0433\u043e \u043f\u0440\u043e\u0446\u0435\u0441\u0441\u0430 Vega.", L"Impossibile incorporare la finestra di Vega appena avviata."},
        {L"Vega is embedded. Its navigation pipe is unavailable.", L"Okno Vega jest osadzone. Kana\u0142 nawigacji jest niedost\u0119pny.", L"Vega ist eingebettet. Der Navigationskanal ist nicht verf\u00fcgbar.", L"\u041e\u043a\u043d\u043e Vega \u0432\u0441\u0442\u0440\u043e\u0435\u043d\u043e. \u041a\u0430\u043d\u0430\u043b \u043d\u0430\u0432\u0438\u0433\u0430\u0446\u0438\u0438 \u043d\u0435\u0434\u043e\u0441\u0442\u0443\u043f\u0435\u043d.", L"Vega \u00e8 incorporato, ma il canale di navigazione non \u00e8 disponibile."},
        {L"Opening Internet Explorer's error page...", L"Otwieranie strony b\u0142\u0119du programu Internet Explorer\u2026", L"Die Fehlerseite von Internet Explorer wird ge\u00f6ffnet\u2026", L"\u041e\u0442\u043a\u0440\u044b\u0432\u0430\u0435\u0442\u0441\u044f \u0441\u0442\u0440\u0430\u043d\u0438\u0446\u0430 \u043e\u0448\u0438\u0431\u043a\u0438 Internet Explorer\u2026", L"Apertura della pagina di errore di Internet Explorer..."},
        {L"Could not update the Cat whitelist.", L"Nie uda\u0142o si\u0119 zapisa\u0107 wyj\u0105tk\u00f3w Cat.", L"Die Cat-Ausnahmen konnten nicht gespeichert werden.", L"\u041d\u0435 \u0443\u0434\u0430\u043b\u043e\u0441\u044c \u0441\u043e\u0445\u0440\u0430\u043d\u0438\u0442\u044c \u0438\u0441\u043a\u043b\u044e\u0447\u0435\u043d\u0438\u044f Cat.", L"Impossibile aggiornare le eccezioni di Cat."},
        {L"Try this address in Internet Explorer? Internet Explorer will apply its own certificate and TLS checks.", L"Otworzy\u0107 ten adres w programie Internet Explorer? Program sprawdzi certyfikat i po\u0142\u0105czenie TLS.", L"Diese Adresse in Internet Explorer \u00f6ffnen? Internet Explorer pr\u00fcft das Zertifikat und die TLS-Verbindung.", L"\u041e\u0442\u043a\u0440\u044b\u0442\u044c \u044d\u0442\u043e\u0442 \u0430\u0434\u0440\u0435\u0441 \u0432 Internet Explorer? \u0411\u0440\u0430\u0443\u0437\u0435\u0440 \u043f\u0440\u043e\u0432\u0435\u0440\u0438\u0442 \u0441\u0435\u0440\u0442\u0438\u0444\u0438\u043a\u0430\u0442 \u0438 \u0441\u043e\u0435\u0434\u0438\u043d\u0435\u043d\u0438\u0435 TLS.", L"Provare ad aprire questo indirizzo in Internet Explorer? Internet Explorer applicher\u00e0 i propri controlli sui certificati e su TLS."},
    };
    const Wide lang = UserUiCulture();
    const bool italian = lang == L"it" || HasPrefix(lang, L"it-");
    if (italian)
    {
        // These newer host messages have no entry in the older language tables.
        if (source == L"Could not secure or lock the Jade profile.")
            return L"Impossibile proteggere o bloccare il profilo di Jade.";
        if (source == L"The active Jade browser could not accept this tab.")
            return L"Il browser Jade in esecuzione non ha potuto aprire questa scheda.";
        if (source == L"Could not create the temporary InPrivate profile. Jade did not open the page.")
            return L"Impossibile creare il profilo InPrivate temporaneo. Jade non ha aperto la pagina.";
        if (source == L"%ORIGIN% wants to access MIDI devices.")
            return L"%ORIGIN% vuole accedere ai dispositivi MIDI.";
    }
    for (const auto& text : messages)
        if (source == text.en)
            return HasPrefix(lang,L"pl") ? text.pl : HasPrefix(lang,L"de") ? text.de :
                HasPrefix(lang,L"ru") ? text.ru : italian ? text.it : text.en;
    return source;
}

Wide JadeSetting(const wchar_t* name, const wchar_t* fallback)
{
    CRegKey key;
    ULONG size = 0;
    if (key.Open(HKEY_CURRENT_USER, settings, KEY_QUERY_VALUE) != ERROR_SUCCESS ||
        key.QueryStringValue(name, NULL, &size) != ERROR_SUCCESS || !size || size > 32768)
        return fallback;
    std::vector<wchar_t> text(size);
    return key.QueryStringValue(name, &text[0], &size) == ERROR_SUCCESS ? Wide(&text[0]) : Wide(fallback);
}

bool JadeWriteSetting(const wchar_t* name, const Wide& value)
{
    CRegKey key;
    return key.Create(HKEY_CURRENT_USER, settings, NULL, 0, KEY_SET_VALUE) == ERROR_SUCCESS &&
        key.SetStringValue(name, value.c_str()) == ERROR_SUCCESS;
}

ULONGLONG JadeSettingsRevision()
{
    CRegKey key;
    FILETIME stamp = {};
    if (key.Open(HKEY_CURRENT_USER, settings, KEY_QUERY_VALUE) != ERROR_SUCCESS ||
        RegQueryInfoKeyW(key, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, &stamp))
        return 0;
    return (static_cast<ULONGLONG>(stamp.dwHighDateTime) << 32) | stamp.dwLowDateTime;
}

namespace
{
    const wchar_t scriptsKey[] = L"Software\\Jade\\Userscripts";

    bool PickFile(HWND owner, bool save, const wchar_t* filter, const wchar_t* extension,
                  wchar_t (&path)[MAX_PATH])
    {
        OPENFILENAMEW select = {};
        select.lStructSize = sizeof(select);
        select.hwndOwner = owner;
        select.lpstrFilter = filter;
        select.lpstrDefExt = extension;
        select.lpstrFile = path;
        select.nMaxFile = MAX_PATH;
        select.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST |
            (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        return (save ? GetSaveFileNameW(&select) : GetOpenFileNameW(&select)) != FALSE;
    }

    bool ReadText(const Wide& path, Wide& text)
    {
        Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL));
        if (!file.valid()) return false;
        LARGE_INTEGER size = {};
        if (!GetFileSizeEx(file.get(), &size) || size.QuadPart <= 0 || size.QuadPart > 512 * 1024) return false;
        std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
        DWORD read = 0;
        if (!ReadFile(file.get(), &bytes[0], static_cast<DWORD>(bytes.size()), &read, NULL) ||
            read != bytes.size() || bytes.find('\0') != std::string::npos) return false;
        if (bytes.compare(0, 3, "\xef\xbb\xbf") == 0) bytes.erase(0, 3);
        const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
            static_cast<int>(bytes.size()), NULL, 0);
        if (!length) return false;
        text.resize(length);
        return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
            static_cast<int>(bytes.size()), &text[0], length) == length;
    }

    Wide ScriptName(const Wide& text)
    {
        const size_t start = text.find(L"// ==UserScript==");
        const size_t end = text.find(L"// ==/UserScript==");
        if (start == Wide::npos || end == Wide::npos || end <= start) return Wide();
        for (size_t pos = text.find(L'\n',start); pos < end; pos = text.find(L'\n', pos+1))
        {
            size_t line = text.find_first_not_of(L" \t", pos+1);
            if (line >= end || text.compare(line,2,L"//")) continue;
            line = text.find_first_not_of(L" \t",line+2);
            if (line >= end || text.compare(line,5,L"@name") ||
                (text[line+5] != L' ' && text[line+5] != L'\t')) continue;
            line = text.find_first_not_of(L" \t",line+5);
            if (line >= end) continue;
            return text.substr(line,(std::min)(size_t(160),text.find_first_of(L"\r\n",line)-line));
        }
        return Wide();
    }

    struct ScriptList { std::vector<Wide> ids; };
    void ListScripts(HWND dialog, ScriptList& state)
    {
        HWND list = GetDlgItem(dialog,551);
        SendMessageW(list,LB_RESETCONTENT,0,0);
        state.ids.clear();
        CRegKey root;
        if (root.Open(HKEY_CURRENT_USER,scriptsKey,KEY_READ) != ERROR_SUCCESS) return;
        for (DWORD i=0; i<128; ++i)
        {
            wchar_t id[64] = {}; DWORD count = _countof(id);
            if (root.EnumKey(i,id,&count) != ERROR_SUCCESS) break;
            CRegKey item; wchar_t name[192] = {}; ULONG length = _countof(name); DWORD enabled = 0;
            if (item.Open(root,id,KEY_READ) || item.QueryStringValue(L"Name",name,&length)) continue;
            item.QueryDWORDValue(L"Enabled",enabled);
            Wide label = (enabled ? L"[+] " : L"[-] ") + Wide(name);
            SendMessageW(list,LB_ADDSTRING,0,reinterpret_cast<LPARAM>(label.c_str()));
            state.ids.push_back(id);
        }
    }

    BOOL CALLBACK ApplyDialogFont(HWND child, LPARAM font)
    {
        SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), FALSE);
        return TRUE;
    }

    void UseSystemDialogFont(HWND dialog)
    {
        LOGFONTW spec = {};
        HFONT original = reinterpret_cast<HFONT>(SendMessageW(dialog, WM_GETFONT, 0, 0));
        if (!original || !GetObjectW(original, sizeof(spec), &spec)) return;
        wcscpy_s(spec.lfFaceName, LOBYTE(LOWORD(GetVersion())) >= 6 ? L"Segoe UI" : L"Tahoma");
        HFONT font = CreateFontIndirectW(&spec);
        if (!font) return;
        if (!SetPropW(dialog, L"JadeDialogFont", font)) { DeleteObject(font); return; }
        ApplyDialogFont(dialog, reinterpret_cast<LPARAM>(font));
        EnumChildWindows(dialog, ApplyDialogFont, reinterpret_cast<LPARAM>(font));
    }

    // Returns a copy of a dialog, in English if |language| has none. Windows
    // 2000 and XP measure a property sheet with their 8 point font. Pages in
    // 9 points would be cut off at the right and the bottom.
    std::vector<DWORD> DialogTemplate(HMODULE module, UINT id, WORD language)
    {
        std::vector<DWORD> copy;
        HRSRC res = FindResourceExW(module, RT_DIALOG, MAKEINTRESOURCEW(id), language);
        if (!res) res = FindResourceExW(module, RT_DIALOG, MAKEINTRESOURCEW(id), MAKELANGID(LANG_ENGLISH, SUBLANG_DEFAULT));
        HGLOBAL data = res ? LoadResource(module, res) : NULL;
        const void* bytes = data ? LockResource(data) : NULL;
        if (!bytes) return copy;
        const DWORD size = SizeofResource(module, res);
        copy.resize(size / sizeof(DWORD) + 1);
        memcpy(&copy[0], bytes, size);
        WORD* field = reinterpret_cast<WORD*>(&copy[0]);
        // DLGTEMPLATEEX has 13 words, the menu, the class, the title and the point size.
        if (LOBYTE(LOWORD(GetVersion())) < 6 && field[0] == 1 && field[1] == 0xFFFF)
        {
            field += 13;
            for (int i = 0; i < 3; ++i)
                field += *field == 0xFFFF ? 2 : wcslen(reinterpret_cast<const wchar_t*>(field)) + 1;
            if (*field == 9) *field = 8;
        }
        return copy;
    }

    INT_PTR CALLBACK ScriptsProc(HWND dialog, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_NCDESTROY) {
            HFONT font = static_cast<HFONT>(RemovePropW(dialog, L"JadeDialogFont"));
            if (font) DeleteObject(font);
        }
        if (msg == WM_INITDIALOG) UseSystemDialogFont(dialog);
        auto state = reinterpret_cast<ScriptList*>(GetWindowLongPtrW(dialog,DWLP_USER));
        if (msg == WM_INITDIALOG)
        {
            SetWindowLongPtrW(dialog,DWLP_USER,l);
            ListScripts(dialog,*reinterpret_cast<ScriptList*>(l));
            return TRUE;
        }
        if (msg != WM_COMMAND || !state) return FALSE;
        const WORD action = LOWORD(w);
        if (action == IDOK || action == IDCANCEL) { EndDialog(dialog,0); return TRUE; }
        if (action < 552 || action > 554) return FALSE;
        CRegKey root;
        LONG err = root.Create(HKEY_CURRENT_USER,scriptsKey,NULL,0,KEY_READ | KEY_WRITE);
        if (!err && action == 552)
        {
            wchar_t path[MAX_PATH] = {};
            const wchar_t* filter = PRIMARYLANGID(OptionsLanguage()) == LANG_ITALIAN ?
                L"Script utente (*.user.js)\0*.user.js\0" : L"Userscript (*.user.js)\0*.user.js\0";
            if (!PickFile(dialog,false,filter,L"user.js",path)) return TRUE;
            Wide source;
            const Wide name = ReadText(path,source) ? ScriptName(source) : Wide();
            if (name.empty() || state->ids.size() >= 128) err = ERROR_INVALID_DATA;
            else
            {
                CRegKey item;
                const Wide id = NewTicket();
                if (id.empty()) err = ERROR_GEN_FAILURE;
                if (!err) err = item.Create(root,id.c_str());
                if (!err) err = item.SetStringValue(L"Source",source.c_str());
                if (!err) err = item.SetStringValue(L"Name",name.c_str());
                if (!err) err = item.SetDWORDValue(L"Enabled",1);
                if (err && !id.empty()) root.DeleteSubKey(id.c_str());
            }
        }
        else if (!err)
        {
            const LRESULT index = SendDlgItemMessageW(dialog,551,LB_GETCURSEL,0,0);
            if (index < 0 || static_cast<size_t>(index) >= state->ids.size()) return TRUE;
            const Wide& id = state->ids[index];
            if (action == 554) err = root.DeleteSubKey(id.c_str());
            else
            {
                CRegKey item; DWORD enabled = 0;
                err = item.Open(root,id.c_str(),KEY_QUERY_VALUE | KEY_SET_VALUE);
                if (!err) err = item.QueryDWORDValue(L"Enabled",enabled);
                if (!err) err = item.SetDWORDValue(L"Enabled",!enabled);
            }
        }
        if (err) MessageBoxW(dialog,_com_error(HRESULT_FROM_WIN32(err)).ErrorMessage(),L"Jade",MB_ICONERROR);
        else JadeWriteSetting(L"ScriptsRevision",NewTicket());
        ListScripts(dialog,*state);
        return TRUE;
    }

    void ShowRuleListDate(HWND dialog, LANGID language)
    {
        const Wide profile = JadePrimaryProfile();
        const Wide engine = ModuleDirectory() + L"\\vega";
        for (const auto& dir : {profile, engine})
        {
            WIN32_FILE_ATTRIBUTE_DATA attrs = {};
            FILETIME local = {};
            SYSTEMTIME time = {};
            wchar_t date[64] = {};
            if (dir.empty() || !GetFileAttributesExW((dir + L"\\cat_filters.txt").c_str(),
                    GetFileExInfoStandard, &attrs) ||
                !FileTimeToLocalFileTime(&attrs.ftLastWriteTime, &local) ||
                !FileTimeToSystemTime(&local, &time) ||
                !GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &time, NULL, date, _countof(date)))
                continue;
            const Wide label = Label(language, 621) + L" " + date;
            SetDlgItemTextW(dialog, 537, label.c_str());
            return;
        }
        SetDlgItemTextW(dialog, 537, Label(language, 622).c_str());
    }

    bool Transfer(HWND dialog, DialogState& state, bool save)
    {
        wchar_t path[MAX_PATH] = {};
        if (!PickFile(dialog,save,L"Jade (*.ini)\0*.ini\0",L"ini",path)) return true;
        const wchar_t* const keys[] = {lists[0],lists[1],lists[2],lists[3],L"CatEnabled",L"Appearance",L"AllowAV1"};
        Wide values[7];
        if (save)
        {
            Capture(dialog,state);
            for (int i=0;i<4;++i) values[i]=state.lines[i];
            values[4]=IsDlgButtonChecked(dialog,523) ? L"1" : L"0";
            values[5]=std::to_wstring(SendDlgItemMessageW(dialog,524,CB_GETCURSEL,0,0));
            values[6]=std::to_wstring(SendDlgItemMessageW(dialog,525,CB_GETCURSEL,0,0));
            Wide text=L"[Jade]\r\n";
            for (int i=0;i<7;++i)
            {
                text += Wide(keys[i])+L"=";
                for (wchar_t ch : values[i])
                {
                    if (ch==L'\n') text+=L"\\n";
                    else if (ch==L'\\') text+=L"\\\\";
                    else if (ch!=L'\r') text+=ch;
                }
                text+=L"\r\n";
            }
            const int bytes=WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),NULL,0,NULL,NULL);
            if (!bytes) return false;
            std::string body(bytes,'\0');
            if (!WideCharToMultiByte(CP_UTF8,0,text.data(),static_cast<int>(text.size()),&body[0],bytes,NULL,NULL)) return false;
            const Wide temp=Wide(path)+L"."+NewTicket()+L".tmp";
            Handle file(CreateFileW(temp.c_str(),GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL));
            DWORD written=0;
            if (!file.valid()) return false;
            const bool ok=WriteFile(file.get(),body.data(),static_cast<DWORD>(body.size()),&written,NULL) && written==body.size();
            file.reset();
            if (ok && MoveFileExW(temp.c_str(),path,MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
            DeleteFileW(temp.c_str());
            return false;
        }
        Wide text;
        if (!ReadText(path,text) || text.compare(0,6,L"[Jade]")) return false;
        for (int i=0;i<7;++i)
        {
            const Wide prefix=L"\n"+Wide(keys[i])+L"=";
            const size_t mark=text.find(prefix);
            if (mark==Wide::npos) return false;
            const size_t start=mark+prefix.size();
            const auto value=text.substr(start,text.find_first_of(L"\r\n",start)-start);
            for (size_t n=0;n<value.size();++n)
            {
                if (value[n]!=L'\\') values[i]+=value[n];
                else if (++n>=value.size()) return false;
                else if (value[n]==L'n') values[i]+=L"\r\n";
                else if (value[n]==L'\\') values[i]+=L'\\';
                else return false;
            }
            if (values[i].size()>32000) return false;
        }
        if ((values[4]!=L"0" && values[4]!=L"1") || (values[6]!=L"0" && values[6]!=L"1") ||
            (values[5]!=L"0" && values[5]!=L"1" && values[5]!=L"2")) return false;
        for (int i=0;i<4;++i) state.lines[i]=values[i];
        SetDlgItemTextW(dialog,522,state.lines[state.selected].c_str());
        CheckDlgButton(dialog,523,values[4]==L"1" ? BST_CHECKED : BST_UNCHECKED);
        SendDlgItemMessageW(dialog,524,CB_SETCURSEL,_wtoi(values[5].c_str()),0);
        SendDlgItemMessageW(dialog,525,CB_SETCURSEL,_wtoi(values[6].c_str()),0);
        return true;
    }

    bool SaveOptions(HWND dialog, DialogState& state)
    {
        Capture(dialog, state);
        CRegKey key;
        LONG err = key.Create(HKEY_CURRENT_USER, settings, NULL, 0, KEY_SET_VALUE);
        for (int i = 0; i < 4 && !err; ++i) err = key.SetStringValue(lists[i], state.lines[i].c_str());
        if (!err) err = key.SetStringValue(L"CatSettingsSaved", L"1");
        if (!err) err = key.SetStringValue(L"CatEnabled", IsDlgButtonChecked(dialog,523) ? L"1" : L"0");
        const LRESULT theme = SendDlgItemMessageW(dialog,524,CB_GETCURSEL,0,0);
        if (!err) err = key.SetStringValue(L"Appearance", theme == 0 ? L"0" : theme == 1 ? L"1" : L"2");
        if (!err) err = key.SetStringValue(L"AllowAV1",
            SendDlgItemMessageW(dialog,525,CB_GETCURSEL,0,0) == 1 ? L"1" : L"0");
        if (err) MessageBoxW(dialog, _com_error(HRESULT_FROM_WIN32(err)).ErrorMessage(), L"Jade", MB_ICONERROR);
        return !err;
    }

    INT_PTR CALLBACK OptionsProc(HWND dialog, UINT msg, WPARAM w, LPARAM l)
    {
        if (msg == WM_NCDESTROY) {
            HFONT font = static_cast<HFONT>(RemovePropW(dialog, L"JadeDialogFont"));
            if (font) DeleteObject(font);
        }
        if (msg == WM_INITDIALOG) UseSystemDialogFont(dialog);
        auto state = reinterpret_cast<DialogState*>(GetWindowLongPtrW(dialog, DWLP_USER));
        if (msg == WM_INITDIALOG)
        {
            state = reinterpret_cast<DialogState*>(reinterpret_cast<const PROPSHEETPAGEW*>(l)->lParam);
            SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(state));
            for (int i = 0; i < 4; ++i) state->lines[i] = JadeSetting(lists[i], i ? L"" : defaults);
            if (JadeSetting(L"CatSettingsSaved",L"0") != L"1")
            {
                const Wide primary = JadePrimaryProfile();
                Wide domains;
                if (!primary.empty() && (ReadText(primary + L"\\cat_whitelist.txt",domains) ||
                                         ReadText(primary + L"\\adblock_whitelist.txt",domains)))
                    state->lines[1] = domains;
            }
            ShowRuleListDate(dialog,state->language);
            SetDlgItemTextW(dialog,535,Label(state->language,606).c_str());
            SetDlgItemTextW(dialog,536,ChromiumLabel("DeleteData").c_str());
            FillCombo(dialog, 521, 601, 4, 0, state->language);
            SendDlgItemMessageW(dialog, 522, EM_LIMITTEXT, 32000, 0);
            SetDlgItemTextW(dialog, 522, state->lines[0].c_str());
            CheckDlgButton(dialog, 523, JadeSetting(L"CatEnabled",L"1") == L"0" ? BST_UNCHECKED : BST_CHECKED);
            int appearance = _wtoi(JadeSetting(L"Appearance",L"2").c_str());
            FillCombo(dialog, 524, 608, 3, appearance >= 0 && appearance <= 2 ? appearance : 2, state->language);
            FillCombo(dialog, 525, 611, 2, JadeSetting(L"AllowAV1",L"0") == L"1", state->language);
            EnableWindow(GetDlgItem(dialog, 528), FALSE);
            return TRUE;
        }
        if (msg == WM_NOTIFY && state && reinterpret_cast<NMHDR*>(l)->code == PSN_APPLY)
        {
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, SaveOptions(dialog, *state) ? PSNRET_NOERROR : PSNRET_INVALID);
            return TRUE;
        }
        if (msg != WM_COMMAND || !state) return FALSE;
        switch (LOWORD(w))
        {
        case 522:
            if (HIWORD(w) == EN_CHANGE) PropSheet_Changed(GetParent(dialog), dialog);
            return TRUE;
        case 523:
            PropSheet_Changed(GetParent(dialog), dialog);
            return TRUE;
        case 524: case 525:
            if (HIWORD(w) == CBN_SELCHANGE) PropSheet_Changed(GetParent(dialog), dialog);
            return TRUE;
        case 521:
            if (HIWORD(w) == CBN_SELCHANGE)
            {
                const LRESULT item = SendDlgItemMessageW(dialog, 521, CB_GETCURSEL, 0, 0);
                if (item < 0 || item >= 4) return TRUE;
                Capture(dialog, *state);
                state->selected = static_cast<int>(item);
                SetDlgItemTextW(dialog, 522, state->lines[item].c_str());
            }
            return TRUE;
        case 526: case 527:
            EnableWindow(GetDlgItem(dialog, 528), IsDlgButtonChecked(dialog, 526) ||
                IsDlgButtonChecked(dialog, 527));
            return TRUE;
        case 530:
            {
                const HMODULE module=_AtlBaseModule.GetModuleInstance();
                const std::vector<DWORD> bytes=DialogTemplate(module,550,state->language);
                ScriptList scripts;
                if (!bytes.empty()) DialogBoxIndirectParamW(module,reinterpret_cast<const DLGTEMPLATE*>(&bytes[0]),
                    dialog,ScriptsProc,reinterpret_cast<LPARAM>(&scripts));
            }
            return TRUE;
        case 531: case 532:
            if (!Transfer(dialog,*state,LOWORD(w)==531))
                MessageBoxW(dialog,_com_error(HRESULT_FROM_WIN32(ERROR_INVALID_DATA)).ErrorMessage(),L"Jade",MB_ICONERROR);
            return TRUE;
        case 533:
            if (!JadeCopyReport(dialog)) MessageBeep(MB_ICONWARNING);
            return TRUE;
        case 534:
            {
                Wide path=DiagnosticFile(L"Jade.log");
                size_t slash=path.find_last_of(L'\\');
                if (slash!=Wide::npos) ShellExecuteW(dialog,L"open",path.substr(0,slash).c_str(),NULL,NULL,SW_SHOWNORMAL);
            }
            return TRUE;
        case 529:
            if (!JadeWriteSetting(L"UpdateLists", NewTicket()))
                MessageBoxW(dialog, Label(state->language, 620).c_str(), L"Cat", MB_ICONERROR);
            else EnableWindow(GetDlgItem(dialog,529), FALSE);
            return TRUE;
        case 528:
            {
                DWORD flags = (IsDlgButtonChecked(dialog,526) ? DELETE_BROWSING_HISTORY_COOKIES : 0) |
                    (IsDlgButtonChecked(dialog,527) ? DELETE_BROWSING_HISTORY_TIF : 0);
                if (!flags) return TRUE;
                HRESULT hr = ClearJadeBrowsingHistory(flags);
                Trace(L"Jade Options clear browsing data", hr);
                if (FAILED(hr)) MessageBoxW(dialog, _com_error(hr).ErrorMessage(), L"Jade", MB_ICONERROR);
                else
                {
                    CheckDlgButton(dialog, 526, BST_UNCHECKED);
                    CheckDlgButton(dialog, 527, BST_UNCHECKED);
                    EnableWindow(GetDlgItem(dialog, 528), FALSE);
                }
            }
            return TRUE;
        }
        return FALSE;
    }
}

void UseJadeDialogFont(HWND dialog) { UseSystemDialogFont(dialog); }

HRESULT ShowJadeOptions(HWND parent);

class ATL_NO_VTABLE JadeOptions : public CComObjectRootEx<CComSingleThreadModel>,
    public CComCoClass<JadeOptions, &CLSID_JadeOptions>, public IObjectWithSiteImpl<JadeOptions>,
    public IOleCommandTarget
{
public:
    DECLARE_NO_REGISTRY()
    DECLARE_NOT_AGGREGATABLE(JadeOptions)
    BEGIN_COM_MAP(JadeOptions)
        COM_INTERFACE_ENTRY(IObjectWithSite)
        COM_INTERFACE_ENTRY(IOleCommandTarget)
    END_COM_MAP()

    STDMETHOD(QueryStatus)(const GUID*, ULONG count, OLECMD cmds[], OLECMDTEXT*)
    {
        if (!cmds) return E_POINTER;
        for (ULONG i = 0; i < count; ++i) cmds[i].cmdf = OLECMDF_SUPPORTED | OLECMDF_ENABLED;
        return S_OK;
    }
    STDMETHOD(Exec)(const GUID*, DWORD, DWORD, VARIANT*, VARIANT*)
    {
        HWND parent = NULL;
        CComQIPtr<IOleWindow> window(m_spUnkSite);
        if (window) window->GetWindow(&parent);
        return ShowJadeOptions(parent);
    }
};
OBJECT_ENTRY_AUTO(CLSID_JadeOptions, JadeOptions)

HRESULT ShowJadeOptions(HWND parent)
{
        DialogState state = {};
        state.language = OptionsLanguage();
        HMODULE module = _AtlBaseModule.GetModuleInstance();
        struct Page { UINT dialog, title; DLGPROC proc; } const source[] = {
            {520, 630, OptionsProc}, {560, 631, JadePrivacyPage},
            {580, 633, JadeDiagnosticsPage}, {590, 634, JadePerformancePage}};
        PROPSHEETPAGEW pages[_countof(source)] = {};
        Wide titles[_countof(source)];
        std::vector<DWORD> templates[_countof(source)]; // The common controls may edit a template.
        INITCOMMONCONTROLSEX controls = {sizeof(controls), ICC_LISTVIEW_CLASSES};
        InitCommonControlsEx(&controls);
        // The Diagnostics page starts with an answer instead of blanks.
        JadeAskEngines(1);
        for (int i = 0; i < _countof(source); ++i)
        {
            templates[i] = DialogTemplate(module, source[i].dialog, state.language);
            if (templates[i].empty()) return HRESULT_FROM_WIN32(GetLastError());
            titles[i] = Label(state.language, source[i].title);
            pages[i].dwSize = sizeof(pages[i]);
            pages[i].dwFlags = PSP_DLGINDIRECT | PSP_USETITLE;
            pages[i].hInstance = module;
            pages[i].pResource = reinterpret_cast<const DLGTEMPLATE*>(&templates[i][0]);
            pages[i].pszTitle = titles[i].c_str();
            pages[i].pfnDlgProc = source[i].proc;
            pages[i].lParam = reinterpret_cast<LPARAM>(&state);
        }
        const Wide caption = Label(state.language, 600);
        PROPSHEETHEADERW sheet = {};
        sheet.dwSize = PROPSHEETHEADERW_V1_SIZE;
        sheet.dwFlags = PSH_PROPSHEETPAGE | PSH_USEHICON | PSH_NOCONTEXTHELP;
        sheet.hwndParent = parent;
        sheet.hInstance = module;
        sheet.hIcon = LoadIconW(module, MAKEINTRESOURCEW(128));
        sheet.pszCaption = caption.c_str();
        sheet.nPages = _countof(pages);
        sheet.ppsp = pages;
        return PropertySheetW(&sheet) == -1 ? E_FAIL : S_OK;
}
