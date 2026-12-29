// Native dialogs for alert, confirm, prompt and leaving a page. Included by
// Control.cpp only. The question runs in a modal loop of IE's tab thread, and
// the tab can close meanwhile. So the runner owns itself and the tab holds
// nothing but the shared request.
class JadeScriptDialog
{
public:
    using Reply = std::function<void(const std::string& answer)>;
    struct Request
    {
        std::string token, kind;
        bool offerStop = false;
        HWND view = NULL;
        CComPtr<IOleInPlaceFrame> frame;
        Wide caption, text, initial;
        Reply reply;
        // Set while the dialog runs.
        bool closed = false, open = false;
        HWND box = NULL;
    };

    ~JadeScriptDialog() { Close(); }

    bool Open(std::shared_ptr<Request> request)
    {
        Close();
        Runner* runner = new Runner(request);
        // A posted message starts the modal loop outside the pipe handler.
        if (!runner->Create(HWND_MESSAGE))
        {
            delete runner;
            return false;
        }
        if (!runner->PostMessage(Runner::kRun))
        {
            runner->DestroyWindow();
            return false;
        }
        request_ = request;
        return true;
    }

    const std::string Token() const { return request_ && !request_->closed ? request_->token : std::string(); }

    // Closes the question without an answer.
    void Close()
    {
        const std::shared_ptr<Request> request = std::move(request_);
        request_.reset();
        if (!request) return;
        request->closed = true;
        request->reply = nullptr;
        if (!request->open) return;
        if (!request->box) ::EnumThreadWindows(::GetCurrentThreadId(), FindBox, reinterpret_cast<LPARAM>(request.get()));
        if (request->box) ::EndDialog(request->box, IDCANCEL);
    }

private:
    static BOOL CALLBACK FindBox(HWND window, LPARAM context)
    {
        Request& request = *reinterpret_cast<Request*>(context);
        wchar_t type[16] = {}, title[400] = {};
        ::GetClassNameW(window, type, _countof(type));
        ::GetWindowTextW(window, title, _countof(title));
        if (wcscmp(type, L"#32770") || request.caption.compare(0, _countof(title) - 1, title)) return TRUE;
        request.box = window;
        return FALSE;
    }

    class Runner : public CWindowImpl<Runner>
    {
    public:
        static const UINT kRun = WM_APP + 40;
        DECLARE_WND_CLASS(L"Jade.ScriptDialog")
        BEGIN_MSG_MAP(Runner)
            MESSAGE_HANDLER(kRun, OnRun)
        END_MSG_MAP()
        explicit Runner(const std::shared_ptr<Request>& request) : request_(request) {}
        void OnFinalMessage(HWND) override { delete this; }

    private:
        LRESULT OnRun(UINT, WPARAM, LPARAM, BOOL&)
        {
            const std::shared_ptr<Request> request = request_;
            if (!request->closed)
            {
                const std::string answer = Ask(*request);
                if (!request->closed)
                {
                    request->closed = true;
                    const Reply reply = std::move(request->reply);
                    if (reply) reply("DIALOG_REPLY|" + request->token + answer);
                }
            }
            DestroyWindow();
            return 0;
        }

        static std::string Ask(Request& request)
        {
            const CComPtr<IOleInPlaceFrame> frame = request.frame;
            if (frame) frame->EnableModeless(FALSE);
            Wide input;
            bool stop = false;
            INT_PTR result = IDCANCEL;
            {
                const JadeControlStyles styles;
                request.open = true;
                if (!request.closed)
                {
                    if (request.kind == "PROMPT" || request.offerStop)
                    {
                        Form form(request);
                        result = form.Run();
                        input = form.input;
                        stop = form.stop;
                    }
                    else
                    {
                        const UINT type = request.kind == "ALERT" ? MB_OK | MB_ICONWARNING :
                            request.kind == "LEAVE" ? MB_YESNO | MB_ICONQUESTION : MB_OKCANCEL | MB_ICONQUESTION;
                        result = ::MessageBoxW(request.view, request.text.c_str(), request.caption.c_str(),
                            type | MB_SETFOREGROUND);
                    }
                }
                request.open = false;
            }
            if (frame) frame->EnableModeless(TRUE);
            const bool accepted = result == IDOK || result == IDYES;
            std::string text = EncodeUtf8(accepted ? input : Wide());
            int size = Base64EncodeGetRequiredLength(static_cast<int>(text.size()), ATL_BASE64_FLAG_NOCRLF);
            std::string encoded(size + 1, '\0');
            if (text.empty() || !Base64Encode(reinterpret_cast<const BYTE*>(text.data()), static_cast<int>(text.size()),
                    &encoded[0], &size, ATL_BASE64_FLAG_NOCRLF)) size = 0;
            encoded.resize(size);
            return std::string(accepted ? "|1|" : "|0|") + (stop ? "1|" : "0|") + encoded;
        }

        const std::shared_ptr<Request> request_;
    };

    // MessageBox has neither a text field nor a check box.
    class Form
    {
    public:
        explicit Form(Request& request) : request_(request) {}
        Wide input;
        bool stop = false;

        INT_PTR Run()
        {
            struct { DLGTEMPLATE dialog; WORD menu, type, title; } blank = {};
            blank.dialog.style = DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU | DS_SETFOREGROUND;
            return ::DialogBoxIndirectParamW(_AtlBaseModule.GetModuleInstance(), &blank.dialog,
                request_.view, Proc, reinterpret_cast<LPARAM>(this));
        }

    private:
        static const int kText = 100, kEdit = 101, kStop = 102;

        HWND Add(LPCWSTR type, const Wide& text, DWORD style, DWORD extended, int id, int x, int y, int cx, int cy)
        {
            HWND child = ::CreateWindowExW(extended, type, text.c_str(), WS_CHILD | WS_VISIBLE | style, x, y, cx, cy,
                dialog_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), _AtlBaseModule.GetModuleInstance(), NULL);
            if (child) ::SendMessageW(child, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
            return child;
        }

        int Height(HDC dc, const Wide& text, int width)
        {
            RECT bounds = {0, 0, width, 0};
            ::DrawTextW(dc, text.c_str(), -1, &bounds, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
            return bounds.bottom;
        }

        void Build(HWND dialog)
        {
            dialog_ = dialog;
            ::SetWindowTextW(dialog, request_.caption.c_str());
            HDC dc = ::GetDC(dialog);
            const int dpi = ::GetDeviceCaps(dc, LOGPIXELSY);
            const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
            font_ = ::CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY, DEFAULT_PITCH,
                LOBYTE(LOWORD(GetVersion())) >= 6 ? L"Segoe UI" : L"Tahoma");
            HGDIOBJ old = ::SelectObject(dc, font_);
            const int width = px(400), margin = px(14), bar = ::GetSystemMetrics(SM_CXVSCROLL) + px(8);
            const Wide option = JadeChromiumLabel("NoDialogs");
            const int line = Height(dc, L"Ag", width);
            const int wanted = Height(dc, request_.text, width - bar);
            const int optionHeight = request_.offerStop ? Height(dc, option, width - px(22)) + px(4) : 0;
            ::SelectObject(dc, old);
            ::ReleaseDC(dialog, dc);
            const bool question = request_.kind == "PROMPT";
            const bool leave = request_.kind == "LEAVE";
            RECT work = {};
            MONITORINFO monitor = {sizeof(monitor)};
            if (::GetMonitorInfoW(::MonitorFromWindow(request_.view, MONITOR_DEFAULTTONEAREST), &monitor))
                work = monitor.rcWork;
            // A long text scrolls, so the buttons always stay on the screen.
            const int room = (std::max)(static_cast<int>(line * 3), static_cast<int>(work.bottom - work.top) / 2);
            const bool scroll = wanted > room;
            int y = margin;
            const int height = scroll ? room : wanted;
            if (height)
            {
                Add(L"EDIT", request_.text, ES_MULTILINE | ES_READONLY | ES_NOHIDESEL | (scroll ? WS_VSCROLL | WS_TABSTOP : 0),
                    0, kText, margin, y, width, height + px(2));
                y += height + px(10);
            }
            HWND focus = NULL;
            if (question)
            {
                focus = Add(L"EDIT", request_.initial, ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, kEdit,
                    margin, y, width, line + px(8));
                ::SendMessageW(focus, EM_LIMITTEXT, 2000, 0);
                ::SendMessageW(focus, EM_SETSEL, 0, -1);
                y += line + px(18);
            }
            if (request_.offerStop)
            {
                Add(L"BUTTON", option, BS_AUTOCHECKBOX | BS_MULTILINE | BS_TOP | WS_TABSTOP, 0, kStop,
                    margin, y, width, optionHeight);
                y += optionHeight + px(10);
            }
            const int buttonWidth = px(80), buttonHeight = (std::max)(px(24), line + px(9));
            const bool single = request_.kind == "ALERT";
            int x = margin + width - buttonWidth;
            const auto button = [&](int id, const Wide& text, DWORD style)
            {
                HWND control = Add(L"BUTTON", text, style | WS_TABSTOP, 0, id, x, y, buttonWidth, buttonHeight);
                x -= buttonWidth + px(8);
                return control;
            };
            if (!single) button(IDCANCEL, JadeChromiumLabel("Cancel"), BS_PUSHBUTTON);
            HWND accept = button(IDOK, leave ? JadeChromiumLabel("Leave") : Wide(L"OK"), BS_DEFPUSHBUTTON);
            ::SendMessageW(dialog, DM_SETDEFID, IDOK, 0);
            y += buttonHeight + margin;
            RECT frame = {0, 0, width + 2 * margin, y};
            ::AdjustWindowRectEx(&frame, static_cast<DWORD>(::GetWindowLongPtrW(dialog, GWL_STYLE)), FALSE,
                static_cast<DWORD>(::GetWindowLongPtrW(dialog, GWL_EXSTYLE)));
            const int cx = frame.right - frame.left, cy = frame.bottom - frame.top;
            RECT center = work;
            ::GetWindowRect(request_.view, &center);
            const int left = (std::min)((std::max)((center.left + center.right - cx) / 2, work.left), work.right - cx);
            const int top = (std::min)((std::max)((center.top + center.bottom - cy) / 2, work.top), work.bottom - cy);
            ::SetWindowPos(dialog, NULL, left, top, cx, cy, SWP_NOZORDER);
            ::SetFocus(focus ? focus : accept);
        }

        static INT_PTR CALLBACK Proc(HWND dialog, UINT msg, WPARAM w, LPARAM l)
        {
            Form* form = reinterpret_cast<Form*>(::GetWindowLongPtrW(dialog, DWLP_USER));
            if (msg == WM_INITDIALOG)
            {
                form = reinterpret_cast<Form*>(l);
                ::SetWindowLongPtrW(dialog, DWLP_USER, l);
                form->request_.box = dialog;
                form->Build(dialog);
                ::MessageBeep(MB_ICONWARNING);
                return FALSE;
            }
            if (!form) return FALSE;
            if (msg == WM_CTLCOLORSTATIC && reinterpret_cast<HWND>(l) == ::GetDlgItem(dialog, kText))
            {
                ::SetBkColor(reinterpret_cast<HDC>(w), ::GetSysColor(COLOR_BTNFACE));
                ::SetTextColor(reinterpret_cast<HDC>(w), ::GetSysColor(COLOR_BTNTEXT));
                return reinterpret_cast<INT_PTR>(::GetSysColorBrush(COLOR_BTNFACE));
            }
            if (msg == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL))
            {
                if (HWND edit = ::GetDlgItem(dialog, kEdit))
                {
                    std::vector<wchar_t> text(::GetWindowTextLengthW(edit) + 1);
                    ::GetWindowTextW(edit, &text[0], static_cast<int>(text.size()));
                    form->input = &text[0];
                }
                form->stop = ::IsDlgButtonChecked(dialog, kStop) == BST_CHECKED;
                ::EndDialog(dialog, LOWORD(w));
                return TRUE;
            }
            if (msg == WM_DESTROY)
            {
                form->request_.box = NULL;
                if (form->font_) ::DeleteObject(form->font_);
                form->font_ = NULL;
            }
            return FALSE;
        }

        Request& request_;
        HWND dialog_ = NULL;
        HFONT font_ = NULL;
    };

    std::shared_ptr<Request> request_;
};
