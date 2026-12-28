# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarExtractFileDataProvider class definition

/** TarExtractFileDataProvider.qc Copyright (C) 2026 Qore Technologies, s.r.o.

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
#! Extract single file data provider
public class TarExtractFileDataProvider inherits TarDataProviderBase {
    public {
        const ProviderInfo = <DataProviderInfo>{
            "name": "extract",
            "desc": "Extract a single file from a TAR archive",
            "type": "TarExtractFileDataProvider",
            "constructor_options": TarDataProviderBase::ConstructorOptions,
            "supports_request": True,
        };

        #! Response type for action catalog output_type
        static TarExtractFileResponseDataType ResponseType();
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
        return new TarExtractFileRequestDataType();
    }

    private *AbstractDataProviderType getResponseTypeImpl() {
        return new TarExtractFileResponseDataType();
    }

    private auto doRequestImpl(auto req, *hash<auto> request_options) {
        # the paths and locations in the request are the caller's input, also for the code that a host-created
        # provider was lent to: refused before anything is read or written if that code is restricted (issue #6)
        tar_check_caller_path("archive_path", req.archive_path);
        tar_check_caller_location("archive_location", req.archive_location);
        # the entry is always extracted to the file system (the default destination is the current directory)
        tar_check_caller_path("destination", req.destination ?? ".");
        if (!req.entry_name.val()) {
            throw "ASSERTION-ERROR", "entry_name is required and cannot be empty";
        }

        @debug {
            printf("TarExtractFile: entry_name=%y destination=%y\n",
                req.entry_name, req.destination ?? ".");
        }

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

        string entry_name = req.entry_name;
        string destination = req.destination ?? ".";

        # a directory receives the entry below it with its name as its path there, as archive/extract extracts it
        # (with the same checks of the entry's path); any other destination is the file that the entry is written to
        string extracted_to;
        if (is_dir(destination)) {
            # "extract" is an operator: the method is called by name
            call_object_method(tar, "extract", entry_name, <TarExtractOptions>{
                "destination": destination,
                "create_directories": req.create_directories ?? True,
            });
            extracted_to = destination + (destination =~ /[\/\\]$/ ? "" : DirSep) + entry_name;
        } else {
            tar.extractTo(entry_name, destination);
            extracted_to = destination;
        }
        tar.close();

        return {
            "extracted_to": extracted_to,
            "entry_name": entry_name,
        };
    }
}

#! Request type for extract file operation
public class TarExtractFileRequestDataType inherits HashDataType {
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
                "desc": "The tar archive as binary data",
            },
            "archive_location": {
                "type": StringOrNothingType,
                "display_name": "Archive location",
                "short_desc": "Archive location URL",
                "desc": "A FileLocationHandler location URL for the tar archive (alternative to archive_path or archive_data)",
                "example_value": "file:///path/to/archive.tar.gz",
            },
            "entry_name": {
                "type": StringType,
                "display_name": "Entry name",
                "short_desc": "File to extract",
                "desc": "The name/path of the entry to extract",
                "example_value": "data/config.json",
            },
            "destination": {
                "type": StringOrNothingType,
                "display_name": "Destination",
                "short_desc": "Destination path",
                "desc": "Where to extract the file (default: current directory)",
                "example_value": "/tmp/config.json",
            },
            "create_directories": {
                "type": SoftBoolType,
                "display_name": "Create directories",
                "short_desc": "Create missing directories",
                "desc": "If `true`, creates the missing parent directories of the entry below a destination "
                    "directory; if `false`, they are not created, and an entry whose directory does not exist is "
                    "not extracted (an error is raised). The directory of a destination file is never created",
                "default_value": True,
            },
        };
    }

    constructor() : HashDataType("TarExtractFileRequest") {
        addQoreFields(Fields);
        setRequiredGroups((("archive_path", "archive_data", "archive_location"),));
    }
}

#! Response type for extract file operation
public class TarExtractFileResponseDataType inherits HashDataType {
    public {
        const Fields = {
            "extracted_to": {
                "type": StringType,
                "display_name": "Extracted to",
                "short_desc": "Destination path",
                "desc": "Path where the file was extracted",
            },
            "entry_name": {
                "type": StringType,
                "display_name": "Entry name",
                "short_desc": "Extracted entry name",
                "desc": "Name of the entry that was extracted",
            },
        };
    }

    constructor() : HashDataType("TarExtractFileResponse") {
        addQoreFields(Fields);
    }
}
}
