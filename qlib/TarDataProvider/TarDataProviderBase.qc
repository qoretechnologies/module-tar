# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarDataProviderBase class definition

/** TarDataProviderBase.qc Copyright (C) 2026 Qore Technologies, s.r.o.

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
#! Base class for the data providers in this module; it has the limits for reading archives
/** The limits belong to the provider: whoever creates it sets them, and the requests have no option for them

    @since TarDataProvider 1.1
*/
public class TarDataProviderBase inherits AbstractDataProvider {
    public {
        #! Constructor options: the limits for reading archives; see @ref tarlimits "limits" in the tar module
        const ConstructorOptions = {
            "max_entries": <DataProviderOptionInfo>{
                "display_name": "Max Entries",
                "short_desc": "Limit for reading archives",
                "type": AbstractDataProviderType::get(IntType),
                "desc": "the greatest number of entries in an archive; default: 250000",
            },
            "max_entry_size": <DataProviderOptionInfo>{
                "display_name": "Max Entry Size",
                "short_desc": "Limit for reading archives",
                "type": AbstractDataProviderType::get(IntType),
                "desc": "the greatest size in bytes of the content of one entry that is returned in "
                    "memory; default: 1 GiB",
            },
            "max_memory_size": <DataProviderOptionInfo>{
                "display_name": "Max Memory Size",
                "short_desc": "Limit for reading archives",
                "type": AbstractDataProviderType::get(IntType),
                "desc": "the greatest memory in bytes that a request uses for the content that it "
                    "returns and the information about all entries; default: 1 GiB",
            },
            "max_total_size": <DataProviderOptionInfo>{
                "display_name": "Max Total Size",
                "short_desc": "Limit for reading archives",
                "type": AbstractDataProviderType::get(IntType),
                "desc": "the greatest number of bytes that a request unpacks or copies in all; default: 64 GiB",
            },
            "max_ratio": <DataProviderOptionInfo>{
                "display_name": "Max Ratio",
                "short_desc": "Limit for reading archives",
                "type": AbstractDataProviderType::get(IntType),
                "desc": "how many times larger than the archive the data that a request unpacks can be, "
                    "compared from 8 GiB on; default: 200",
            },
        };
    }

    private {
        #! The limits for reading archives
        TarLimits limits;
    }

    #! Creates the object from options
    /** @param opts the options; those that are not in @ref ConstructorOptions are ignored

        @throw OPTION-VALUE-ERROR an option has a wrong type
        @throw TAR-ERROR a limit is less than 1
        @throw PERMISSION-DENIED a limit is higher than the default, and the calling code is restricted from the
        \c PROCESS_CONTROL functional domain, or a sandbox governs it
    */
    constructor(*hash<auto> opts) {
        hash<auto> given += checkOptions("CONSTRUCTOR-OPTION-ERROR", ConstructorOptions,
            opts{keys ConstructorOptions});
        limits = new TarLimits(cast<hash<TarLimitOptions>>(given));
    }

    #! Creates the object with the given limits
    constructor(TarLimits limits) {
        self.limits = limits;
    }
}
}
