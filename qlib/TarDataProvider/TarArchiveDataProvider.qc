# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarArchiveDataProvider class definition

/** TarArchiveDataProvider.qc Copyright (C) 2026 Qore Technologies, s.r.o.

    Permission is hereby granted, free of charge, to any person obtaining a
    copy of this software and associated documentation files (the "Software"),
    to deal in the Software without restriction, including without limitation
    the rights to use, copy, modify, merge, publish, distribute, sublicense,
    and/or sell copies of the Software, and to permit persons to whom the
    Software is furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
    FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
    DEALINGS IN THE SOFTWARE.
*/

#! Contains all public definitions in the TarDataProvider module
public namespace TarDataProvider {
#! Archive operations provider
public class TarArchiveDataProvider inherits TarDataProviderBase {
    public {
        const ProviderInfo = <DataProviderInfo>{
            "name": "archive",
            "desc": "TAR archive operations",
            "type": "TarArchiveDataProvider",
            "constructor_options": TarDataProviderBase::ConstructorOptions,
            "supports_children": True,
        };
    }

    constructor(*hash<auto> opts) : TarDataProviderBase(opts) {
    }

    #! Creates the object with the given limits
    constructor(TarLimits limits) : TarDataProviderBase(limits) {
    }

    string getName() {
        return ProviderInfo.name;
    }

    private *list<string> getChildProviderNamesImpl() {
        return ("create", "extract", "list", "info", "add", "verify", "encrypt", "decrypt", "split", "join");
    }

    private *AbstractDataProvider getChildProviderImpl(string name) {
        switch (name) {
            case "create":
                return new TarCreateArchiveDataProvider(limits);
            case "extract":
                return new TarExtractArchiveDataProvider(limits);
            case "list":
                return new TarListArchiveDataProvider(limits);
            case "info":
                return new TarArchiveInfoDataProvider(limits);
            case "add":
                return new TarAddFilesDataProvider(limits);
            case "verify":
                return new TarVerifyArchiveDataProvider(limits);
            case "encrypt":
                return new TarEncryptArchiveDataProvider(limits);
            case "decrypt":
                return new TarDecryptArchiveDataProvider(limits);
            case "split":
                return new TarSplitArchiveDataProvider(limits);
            case "join":
                return new TarJoinArchiveDataProvider(limits);
        }
        return NOTHING;
    }

    private hash<DataProviderInfo> getStaticInfoImpl() {
        return ProviderInfo;
    }
}
}
