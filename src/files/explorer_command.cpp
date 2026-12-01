#include "files/explorer_menu.h"

#include <new>
#include <shobjidl.h>
#include <shlwapi.h>
#include <wchar.h>

namespace {

// This CLSID also appears in packaging/windows/explorer/AppxManifest.xml.
constexpr CLSID commandClass{0x54715e21, 0x0715, 0x44ba, {0x8a, 0xb9, 0xc2, 0x47, 0xf3, 0x14, 0x78, 0xa3}};
LONG references;

template<class Interface, const IID *interfaceID>
class ShellObject : public Interface {
public:
    ShellObject() { InterlockedIncrement(&references); }
    virtual ~ShellObject() { InterlockedDecrement(&references); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void **result) override
    {
        *result = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown) && !IsEqualIID(iid, *interfaceID))
            return E_NOINTERFACE;
        *result = static_cast<Interface *>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&count); }

    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG remaining = InterlockedDecrement(&count);
        if (!remaining)
            delete this;
        return remaining;
    }

private:
    LONG count = 1;
};

HRESULT sendFiles(IShellItemArray *items, const wchar_t *recipient)
{
    DWORD count = 0;
    if (!items || FAILED(items->GetCount(&count)) || !count)
        return E_INVALIDARG;
    wchar_t exe[2 * MAX_PATH];
    if (!ph_explorer_app_path(exe, ARRAYSIZE(exe)))
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);

    wchar_t command[PH_EXPLORER_MAX_REQUEST];
    int prefix = swprintf(command, ARRAYSIZE(command), L"\"%ls\" " PH_EXPLORER_SWITCH L" %ls", exe, recipient);
    if (prefix < 0)
        return E_INVALIDARG;
    size_t used = prefix;
    for (DWORD i = 0; i < count; i++) {
        IShellItem *item = nullptr;
        HRESULT status = items->GetItemAt(i, &item);
        if (FAILED(status))
            return status;
        PWSTR path = nullptr;
        status = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
        item->Release();
        if (FAILED(status))
            return status;
        size_t size = wcslen(path);
        if (!size || path[size - 1] == L'\\' || wcschr(path, L'"')) {
            CoTaskMemFree(path);
            return E_INVALIDARG;
        }
        if (size + 4 > ARRAYSIZE(command) - used) {
            CoTaskMemFree(path);
            return HRESULT_FROM_WIN32(ERROR_BUFFER_OVERFLOW);
        }
        command[used++] = L' ';
        command[used++] = L'"';
        memcpy(command + used, path, size * sizeof *path);
        used += size;
        command[used++] = L'"';
        command[used] = L'\0';
        CoTaskMemFree(path);
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(exe, command, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &child))
        return HRESULT_FROM_WIN32(GetLastError());
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return S_OK;
}

class SendCommand final : public ShellObject<IExplorerCommand, &IID_IExplorerCommand> {
public:
    SendCommand() = default;
    explicit SendCommand(const ph_explorer_recipient &target) : recipient(target) {}

    HRESULT STDMETHODCALLTYPE GetTitle(IShellItemArray *, PWSTR *title) override
    {
        return SHStrDupW(recipient.id[0] ? recipient.name : L"Porthole", title);
    }

    HRESULT STDMETHODCALLTYPE GetIcon(IShellItemArray *, PWSTR *icon) override
    {
        *icon = nullptr;
        if (recipient.id[0])
            return E_NOTIMPL;
        wchar_t exe[2 * MAX_PATH], location[2 * MAX_PATH + 8];
        if (!ph_explorer_app_path(exe, ARRAYSIZE(exe)))
            return E_NOTIMPL;
        swprintf(location, ARRAYSIZE(location), L"\"%ls\",0", exe);
        return SHStrDupW(location, icon);
    }

    HRESULT STDMETHODCALLTYPE GetToolTip(IShellItemArray *, PWSTR *tip) override
    {
        *tip = nullptr;
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalName(GUID *name) override
    {
        if (!ph_explorer_valid_id(recipient.id)) {
            *name = commandClass;
            if (recipient.id[0])
                name->Data1 ^= 1;
            return S_OK;
        }
        wchar_t guid[39];
        swprintf(guid, ARRAYSIZE(guid), L"{%.8ls-%.4ls-%.4ls-%.4ls-%.12ls}", recipient.id,
                 recipient.id + 8, recipient.id + 12, recipient.id + 16, recipient.id + 20);
        return CLSIDFromString(guid, name);
    }

    HRESULT STDMETHODCALLTYPE GetState(IShellItemArray *, BOOL, EXPCMDSTATE *state) override
    {
        wchar_t exe[2 * MAX_PATH];
        *state = ph_explorer_app_path(exe, ARRAYSIZE(exe)) ? ECS_ENABLED : ECS_HIDDEN;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Invoke(IShellItemArray *items, IBindCtx *) override
    {
        return sendFiles(items, recipient.id[0] ? recipient.id : PH_EXPLORER_PICK);
    }

    HRESULT STDMETHODCALLTYPE GetFlags(EXPCMDFLAGS *flags) override
    {
        *flags = recipient.id[0] ? ECF_DEFAULT : ECF_HASSUBCOMMANDS;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumSubCommands(IEnumExplorerCommand **out) override;

private:
    ph_explorer_recipient recipient{};
};

class Recipients final : public ShellObject<IEnumExplorerCommand, &IID_IEnumExplorerCommand> {
public:
    Recipients()
    {
        count = ph_explorer_recipients(rows);
        wcscpy(rows[count].id, PH_EXPLORER_PICK);
        wcscpy(rows[count].name, L"Choose a recipient…");
        count++;
    }

    Recipients(const Recipients &original) : cursor(original.cursor), count(original.count)
    {
        memcpy(rows, original.rows, sizeof rows);
    }

    HRESULT STDMETHODCALLTYPE Next(ULONG requested, IExplorerCommand **out, ULONG *fetched) override
    {
        if (!out || (requested > 1 && !fetched))
            return E_POINTER;
        ULONG produced = 0;
        while (produced < requested && cursor < count) {
            out[produced] = new (std::nothrow) SendCommand(rows[cursor]);
            if (!out[produced]) {
                for (ULONG i = 0; i < produced; i++)
                    out[i]->Release();
                cursor -= produced;
                if (fetched)
                    *fetched = 0;
                return E_OUTOFMEMORY;
            }
            produced++;
            cursor++;
        }
        if (fetched)
            *fetched = produced;
        return produced == requested ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG requested) override
    {
        if (requested > count - cursor) {
            cursor = count;
            return S_FALSE;
        }
        cursor += requested;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Reset() override
    {
        cursor = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumExplorerCommand **out) override
    {
        *out = new (std::nothrow) Recipients(*this);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    ph_explorer_recipient rows[PH_EXPLORER_MAX_RECIPIENTS + 1]{};
    ULONG cursor = 0;
    ULONG count = 0;
};

HRESULT SendCommand::EnumSubCommands(IEnumExplorerCommand **out)
{
    *out = nullptr;
    if (recipient.id[0])
        return E_NOTIMPL;
    *out = new (std::nothrow) Recipients;
    return *out ? S_OK : E_OUTOFMEMORY;
}

class Factory final : public ShellObject<IClassFactory, &IID_IClassFactory> {
public:
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *outer, REFIID iid, void **out) override
    {
        *out = nullptr;
        if (outer)
            return CLASS_E_NOAGGREGATION;
        auto command = new (std::nothrow) SendCommand;
        if (!command)
            return E_OUTOFMEMORY;
        HRESULT status = command->QueryInterface(iid, out);
        command->Release();
        return status;
    }

    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override
    {
        if (lock)
            InterlockedIncrement(&references);
        else
            InterlockedDecrement(&references);
        return S_OK;
    }
};

} // namespace

extern "C" HRESULT WINAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void **out)
{
    *out = nullptr;
    if (!IsEqualCLSID(clsid, commandClass))
        return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = new (std::nothrow) Factory;
    if (!factory)
        return E_OUTOFMEMORY;
    HRESULT status = factory->QueryInterface(iid, out);
    factory->Release();
    return status;
}

extern "C" HRESULT WINAPI DllCanUnloadNow()
{
    return InterlockedCompareExchange(&references, 0, 0) ? S_FALSE : S_OK;
}
