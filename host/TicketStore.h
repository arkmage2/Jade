#pragma once
#include "Platform.h"

const DWORD kTicketLifetime = 30000;

bool IsTicketId(const std::wstring& ticket);
std::wstring NormalizeTicketId(const std::wstring& ticket);
std::wstring TicketReadyEvent(const std::wstring& ticket);

class TicketStore
{
public:
    bool Publish(const std::wstring& ticket, const std::wstring& target);
    bool Peek(const std::wstring& ticket, std::wstring& target);
    bool Consume(const std::wstring& ticket, std::wstring& target);
    bool Contains(const std::wstring& ticket);
    void Remove(const std::wstring& ticket);

private:
    bool Access(const std::wstring& ticket, const std::wstring* publish, std::wstring* read,
        bool erase = false, bool* alreadyPublished = NULL);
    bool Open();
    Handle mutex_;
    Handle section_;
};
