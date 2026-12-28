# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarArchiveInfoDataProvider class definition

/** TarArchiveInfoDataProvider.qc Copyright (C) 2026 Qore Technologies, s.r.o.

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
#! Archive info data provider
public class TarArchiveInfoDataProvider inherits TarDataProviderBase {
    public {
        const ProviderInfo = <DataProviderInfo>{
            "name": "info",
            "desc": "Get metadata about a TAR archive",
            "type": "TarArchiveInfoDataProvider",
            "constructor_options": TarDataProviderBase::ConstructorOptions,
            "supports_request": True,
        };

        #! Response type for action catalog output_type
        static TarArchiveInfoResponseDataType ResponseType();
    }

    constructor(*hash<auto> opts) : TarDataProviderBase(opts) {
    }

    #! Creates the object with the given limits
    constructor(TarLimits limits) : TarDataProviderBase(limits) {
    }

    string getName() {
        return ProviderInfo.name;
    }

    private hash<DataProviderInfo> getStaticInfoImpl() {
        return ProviderInfo;
    }

    private *AbstractDataProviderType getRequestTypeImpl() {
        return new TarArchiveInfoRequestDataType();
    }

    private *AbstractDataProviderType getResponseTypeImpl() {
        return new TarArchiveInfoResponseDataType();
    }

    private auto doRequestImpl(auto req, *hash<auto> request_options) {
        # the paths and locations in the request are the caller's input, also for the code that a host-created
        # provider was lent to: refused before anything is read or written if that code is restricted (issue #6)
        tar_check_caller_path("archive_path", req.archive_path);
        tar_check_caller_location("archive_location", req.archive_location);
        *binary archive_data = req.archive_data;
        if (!archive_data && req.archive_location) {
            archive_data = FileLocationHandler::getBinaryFileFromLocation(req.archive_location);
        }

        TarFile tar;
        if (archive_data) {
            tar = new TarFile(archive_data, limits);
        } else if (req.archive_path) {
            tar = new TarFile(req.archive_path, "r", NOTHING, limits);
        } else {
            throw "TAR-ERROR", "one of 'archive_path', 'archive_data', or 'archive_location' must be provided";
        }

        list<hash<TarEntryInfo>> entries = tar.entries();

        int total_size = 0;
        int file_count = 0;
        int dir_count = 0;
        int link_count = 0;

        foreach hash<TarEntryInfo> entry in (entries) {
            total_size += entry.size;
            if (entry.is_directory) {
                dir_count++;
            } else if (entry.is_symlink || entry.is_hardlink) {
                link_count++;
            } else {
                file_count++;
            }
        }

        tar.close();

        return {
            "entry_count": entries.size(),
            "file_count": file_count,
            "directory_count": dir_count,
            "link_count": link_count,
            "total_uncompressed_size": total_size,
        };
    }
}

#! Request type for archive info operation
public class TarArchiveInfoRequestDataType inherits HashDataType {
    public {
        const Fields = {
            "archive_path": {
                "type": StringOrNothingType,
                "display_name": "Archive path",
                "short_desc": "Path to the tar archive",
                "desc": "The filesystem path to the tar archive",
                "example_value": "/path/to/archive.tar.gz",
            },
            "archive_data": {
                "type": BinaryOrNothingType,
                "display_name": "Archive data",
                "short_desc": "Binary archive data",
                "desc": "The tar archive as binary data (alternative to archive_path)",
            },
            "archive_location": {
                "type": StringOrNothingType,
                "display_name": "Archive location",
                "short_desc": "Archive location URL",
                "desc": "A FileLocationHandler location URL for the tar archive (alternative to archive_path or archive_data)",
                "example_value": "file:///path/to/archive.tar.gz",
            },
        };
    }

    constructor() : HashDataType("TarArchiveInfoRequest") {
        addQoreFields(Fields);
        setRequiredGroups((("archive_path", "archive_data", "archive_location"),));
    }
}

#! Response type for archive info operation
public class TarArchiveInfoResponseDataType inherits HashDataType {
    public {
        const Fields = {
            "entry_count": {
                "type": IntType,
                "display_name": "Entry count",
                "short_desc": "Total number of entries",
                "desc": "Total number of entries in the archive",
            },
            "file_count": {
                "type": IntType,
                "display_name": "File count",
                "short_desc": "Number of regular files",
                "desc": "Number of regular file entries",
            },
            "directory_count": {
                "type": IntType,
                "display_name": "Directory count",
                "short_desc": "Number of directories",
                "desc": "Number of directory entries",
            },
            "link_count": {
                "type": IntType,
                "display_name": "Link count",
                "short_desc": "Number of links",
                "desc": "Number of symlink and hardlink entries",
            },
            "total_uncompressed_size": {
                "type": IntType,
                "display_name": "Total size",
                "short_desc": "Total uncompressed size",
                "desc": "Total uncompressed size of all entries in bytes",
            },
        };
    }

    constructor() : HashDataType("TarArchiveInfoResponse") {
        addQoreFields(Fields);
    }
}
}
