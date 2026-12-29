// Text balloons for tabs that Windows keeps away from the notification area.
// Included by Control.cpp only. The desktop broker shows the balloon and lives
// as long as this thread holds it.
struct TextNotification
{
    enum State { Shown, Clicked, Ended };
    volatile LONG refs = 2; // The tab and the thread.
    volatile LONG state = Shown;
    std::string token;
    Wide title, text, site;
    Handle cancel;
    HMODULE module = NULL;
    decltype(&::FreeLibraryAndExitThread) exitThread = NULL;

    void Release() { if (!InterlockedDecrement(&refs)) delete this; }
    // The tab no longer needs an answer.
    void Close() { SetEvent(cancel.get()); Release(); }
};

HRESULT ShowTextNotification(TextNotification& notification)
{
    const Wide ticket = NewTicket();
    if (ticket.empty()) return E_FAIL;
    const Handle clicked(CreateJadeEvent(L"JadeNotify_" + ticket + L"_click"));
    const Handle ended(CreateJadeEvent(L"JadeNotify_" + ticket + L"_end"));
    CComPtr<IDispatch> broker;
    HRESULT hr = CreateDesktopBroker(&broker, 5000);
    if (FAILED(hr)) return hr;
    // Automation expects the arguments in reverse order.
    CComVariant arguments[4] = {ticket.c_str(), notification.site.c_str(),
        notification.text.c_str(), notification.title.c_str()};
    DISPPARAMS params = {arguments, NULL, _countof(arguments), 0};
    hr = broker->Invoke(11, IID_NULL, LOCALE_INVARIANT, DISPATCH_METHOD, &params, NULL, NULL, NULL);
    if (FAILED(hr)) return hr;
    // Windows reports the end of a balloon, except when it never showed one.
    // An AppContainer has no named events in common with the broker.
    HANDLE signals[] = {notification.cancel.get(), clicked.get(), ended.get()};
    const DWORD count = clicked.valid() && ended.valid() ? 3 : 1;
    if (WaitForMultipleObjects(count, signals, FALSE, 60000) == WAIT_OBJECT_0 + 1)
        InterlockedExchange(&notification.state, TextNotification::Clicked);
    return S_OK;
}

DWORD WINAPI RunTextNotification(void* context)
{
    auto* const notification = static_cast<TextNotification*>(context);
    const HMODULE module = notification->module;
    const auto exitThread = notification->exitThread;
    const HMODULE ole = GetModuleHandleW(L"ole32.dll");
    const auto initialize = reinterpret_cast<decltype(&::CoInitializeEx)>(GetProcAddress(ole, "CoInitializeEx"));
    const auto uninitialize = reinterpret_cast<decltype(&::CoUninitialize)>(GetProcAddress(ole, "CoUninitialize"));
    HRESULT hr = initialize && uninitialize ? initialize(NULL, COINIT_APARTMENTTHREADED) : E_NOTIMPL;
    if (SUCCEEDED(hr))
    {
        hr = ShowTextNotification(*notification);
        uninitialize();
    }
    Trace(L"Jade notification through the desktop broker", static_cast<DWORD>(hr));
    InterlockedCompareExchange(&notification->state, TextNotification::Ended, TextNotification::Shown);
    notification->Release();
    exitThread(module, 0);
    return 0;
}

// Returns the running notification, or NULL.
TextNotification* StartTextNotification(const std::string& token, const Wide& title,
    const Wide& text, const Wide& site)
{
    std::unique_ptr<TextNotification> notification(new(std::nothrow) TextNotification);
    if (!notification) return NULL;
    notification->token = token;
    notification->title = title;
    notification->text = text;
    notification->site = site;
    notification->cancel.reset(CreateEventW(NULL, TRUE, FALSE, NULL));
    notification->exitThread = reinterpret_cast<decltype(&::FreeLibraryAndExitThread)>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "FreeLibraryAndExitThread"));
    // IE can unload this DLL while the balloon is visible.
    wchar_t path[MAX_PATH] = {};
    const DWORD length = GetModuleFileNameW(_AtlBaseModule.GetModuleInstance(), path, _countof(path));
    if (!notification->cancel.valid() || !notification->exitThread || !length || length >= _countof(path)) return NULL;
    notification->module = LoadLibraryW(path);
    if (!notification->module) return NULL;
    const Handle thread(CreateThread(NULL, 0, RunTextNotification, notification.get(), 0, NULL));
    if (!thread.valid())
    {
        FreeLibrary(notification->module);
        return NULL;
    }
    return notification.release();
}
