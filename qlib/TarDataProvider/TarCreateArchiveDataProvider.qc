# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarCreateArchiveDataProvider class definition

/** TarCreateArchiveDataProvider.qc Copyright (C) 2026 Qore Technologies, s.r.o.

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
#! Create archive data provider
public class TarCreateArchiveDataProvider inherits TarDataProviderBase {
    public {
        const ProviderInfo = <DataProviderInfo>{
            "name": "create",
            "desc": "Create a new TAR archive",
            "type": "TarCreateArchiveDataProvider",
            "constructor_options": TarDataProviderBase::ConstructorOptions,
            "supports_request": True,
        };

        #! Response type for action catalog output_type
        static TarCreateArchiveResponseDataType ResponseType();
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
        return new TarCreateArchiveRequestDataType();
    }

    private *AbstractDataProviderType getResponseTypeImpl() {
        return new TarCreateArchiveResponseDataType();
    }

    private auto doRequestImpl(auto req, *hash<auto> request_options) {
        # the paths and locations in the request are the caller's input, also for the code that a host-created
        # provider was lent to: refused before anything is read or written if that code is restricted (issue #6)
        tar_check_caller_path("archive_path", req.archive_path);
        tar_check_caller_location("output_location", req.output_location);
        tar_check_caller_source_paths("files", req.files);
        if (req.require_entries) {
            if (!req.files && !req.directories) {
                throw "ASSERTION-ERROR", "At least one of 'files' or 'directories' must be provided";
            }
        }

        int compression = getCompressionMethod(req.compression);
        int format = getTarFormat(req.format);
        int level = req.compression_level ?? -1;

        @debug {
            printf("TarCreateArchive: compression=%y format=%y level=%d in_memory=%y\n",
                req.compression ?? "none", req.format ?? "pax", level, !req.archive_path);
        }

        hash<TarCreateOptions> create_opts = <TarCreateOptions>{
            "compression_method": compression,
            "compression_level": level,
            "format": format,
        };

        TarFile tar;
        bool in_memory = !req.archive_path;

        if (in_memory) {
            tar = new TarFile(create_opts, limits);
        } else {
            tar = new TarFile(req.archive_path, "w", create_opts, limits);
        }

        int entry_count = 0;

        # Add entries from files hash
        if (req.files) {
            foreach hash<auto> file in (req.files) {
                string name = file.name;
                if (exists file.data) {
                    tar.add(name, file.data);
                } else if (exists file.text) {
                    tar.add(name, file.text);
                } else if (file.source_path) {
                    tar.addFile(name, file.source_path);
                } else {
                    throw "TAR-ERROR", sprintf("the file '%s' has no data, text or source path", name);
                }
                entry_count++;
            }
        }

        # Add directories
        if (req.directories) {
            foreach string dir in (req.directories) {
                string dir_name = dir;
                if (!dir_name.endsWith("/")) {
                    dir_name += "/";
                }
                tar.addDirectory(dir_name);
                entry_count++;
            }
        }

        *binary archive_data;
        if (in_memory) {
            archive_data = tar.toData();
        }

        tar.close();

        if (in_memory) {
            # Write to output_location if specified
            if (req.output_location) {
                FileLocationHandler::writeFileToLocation(req.output_location, archive_data);
                return {
                    "archive_data": archive_data,
                    "output_location": req.output_location,
                    "entry_count": entry_count,
                    "compression": req.compression ?? "none",
                };
            }
            return {
                "archive_data": archive_data,
                "entry_count": entry_count,
                "compression": req.compression ?? "none",
            };
        }

        return {
            "archive_path": req.archive_path,
            "entry_count": entry_count,
            "compression": req.compression ?? "none",
        };
    }
}

#! Request type for create archive operation
public class TarCreateArchiveRequestDataType inherits HashDataType {
    public {
        const Fields = {
            "archive_path": {
                "type": StringOrNothingType,
                "display_name": "Archive path",
                "short_desc": "Output archive file path",
                "desc": "The path where the tar archive will be created. If not specified, returns binary data.",
                "example_value": "/tmp/backup.tar.gz",
            },
            "output_location": {
                "type": StringOrNothingType,
                "display_name": "Output location",
                "short_desc": "Output location URL",
                "desc": "A FileLocationHandler location URL where the archive will be written (alternative to archive_path)",
                "example_value": "file:///tmp/backup.tar.gz",
            },
            "compression": {
                "type": StringOrNothingType,
                "display_name": "Compression method",
                "short_desc": "Archive compression type",
                "desc": "The compression method to use",
                "example_value": "gzip",
                "allowed_values": AllowedCompressionValues,
            },
            "compression_level": {
                "type": IntOrNothingType,
                "display_name": "Compression level",
                "short_desc": "Compression strength (1-9)",
                "desc": "Compression level from 1 (fastest, least compression) to 9 (slowest, best compression). "
                    "Use -1 or omit for the default level. Typical defaults: gzip=6, bzip2=9, xz=6, zstd=3, lz4=1",
                "example_value": 6,
            },
            "format": {
                "type": StringOrNothingType,
                "display_name": "Archive format",
                "short_desc": "TAR format variant",
                "desc": "The tar format to use",
                "example_value": "pax",
                "allowed_values": AllowedFormatValues,
            },
            "files": {
                "type": new ListDataType("FileEntryList", AutoHashType, True),
                "display_name": "Files",
                "short_desc": "Files to add to archive",
                "desc": "List of file entries. Each entry should have 'name' and one of: 'data' (binary), 'text' (string), or 'source_path' (file path)",
                "example_value": ({"name": "hello.txt", "text": "Hello World"},),
            },
            "directories": {
                "type": new ListDataType("DirList", StringType, True),
                "display_name": "Directories",
                "short_desc": "Empty directories to create",
                "desc": "List of directory entries to add (without content)",
                "example_value": ("subdir/", "another/path/"),
            },
            "require_entries": {
                "type": SoftBoolOrNothingType,
                "display_name": "Require entries",
                "short_desc": "Require at least one entry",
                "desc": "If `true`, raises an error if the archive would be created with no entries. "
                    "Default is `false`, allowing empty archives",
                "example_value": False,
            },
        };
    }

    constructor() : HashDataType("TarCreateArchiveRequest") {
        addQoreFields(Fields);
    }
}

#! Response type for create archive operation
public class TarCreateArchiveResponseDataType inherits HashDataType {
    public {
        const Fields = {
            "archive_path": {
                "type": StringOrNothingType,
                "display_name": "Archive path",
                "short_desc": "Path to created archive",
                "desc": "The filesystem path where the archive was created",
            },
            "archive_data": {
                "type": BinaryOrNothingType,
                "display_name": "Archive data",
                "short_desc": "Archive binary data",
                "desc": "The archive as binary data (when no path was specified)",
            },
            "output_location": {
                "type": StringOrNothingType,
                "display_name": "Output location",
                "short_desc": "Output location URL",
                "desc": "The location URL where the archive was written",
            },
            "entry_count": {
                "type": IntType,
                "display_name": "Entry count",
                "short_desc": "Number of entries added",
                "desc": "Total number of entries added to the archive",
            },
            "compression": {
                "type": StringType,
                "display_name": "Compression",
                "short_desc": "Compression method used",
                "desc": "The compression method that was applied",
            },
        };
    }

    constructor() : HashDataType("TarCreateArchiveResponse") {
        addQoreFields(Fields);
    }
}
}
