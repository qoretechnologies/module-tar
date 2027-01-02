# -*- mode: qore; indent-tabs-mode: nil -*-
#! Qore TarPasswordEncryption class definition

/** TarPasswordEncryption.qc Copyright (C) 2026 Qore Technologies, s.r.o.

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
#! Encrypts and decrypts archives with a password, for the data providers and for \c qtar
/** An encrypted archive has these parts, one after the other:

    |!Bytes|!Content
    |4|the characters \c "TENP"
    |1|the version of the format: 1
    |4|the number of iterations of PBKDF2, the most significant byte first
    |16|the salt
    |16|the initialization vector
    |a multiple of 16|the archive, encrypted with AES-256-CBC
    |32|an authentication code: HMAC-SHA256 of everything before it

    PBKDF2 with HMAC-SHA256 makes 64 bytes from the password in UTF-8 and the salt: the first 32 are the key for AES,
    and the other 32 the key for the authentication code. The code is checked before anything is decrypted.
*/
public class TarPasswordEncryption {
    public {
        #! The first bytes of an archive that is encrypted with a password: "TENP"
        const Magic = <54454e50>;
        #! The first bytes of the format of development versions, which is not read: "TENC"
        const OldMagic = <54454e43>;
        #! The version of the format
        const FormatVersion = 1;
        #! The number of iterations for new archives: what OWASP recommends for PBKDF2 with HMAC-SHA256
        const Iterations = 600000;
        #! The highest number of iterations that is accepted when an archive is read, as each one takes time
        const MaxIterations = 10000000;
        #! The size of the salt in bytes
        const SaltSize = 16;
        #! The size of the initialization vector in bytes
        const IVSize = 16;
        #! The size of each of the two keys in bytes
        const KeySize = 32;
        #! The size of the authentication code in bytes
        const CodeSize = 32;
        #! The size of everything before the encrypted archive in bytes
        const HeaderSize = 9 + SaltSize + IVSize;
        #! The smallest size of an encrypted archive in bytes: the encrypted data has at least one block
        const MinSize = HeaderSize + 16 + CodeSize;
        #! The cipher
        const Cipher = "aes-256-cbc";
    }

    #! Returns @ref True if the data begins as an archive that is encrypted with a password, in any format
    static bool isEncrypted(binary data) {
        binary magic = data.substr(0, 4);
        return magic == Magic || magic == OldMagic;
    }

    #! Encrypts an archive
    /** @param archive the archive
        @param password the password

        @return the encrypted archive

        @throw TAR-ERROR the password is empty
    */
    static binary encryptArchive(binary archive, string password) {
        # not "if (!password)": the string "0" is a password
        if (password == "") {
            throw "TAR-ERROR", "the password is empty";
        }
        binary salt = get_random_bytes(SaltSize);
        binary iv = get_random_bytes(IVSize);
        hash<auto> derived = getKeys(password, salt, Iterations);
        binary data = Magic + FormatVersion.encodeMsb(1) + Iterations.encodeMsb(4) + salt + iv
            + encrypt(Cipher, archive, derived.cipher, iv);
        return data + hmac("sha256", data, derived.code);
    }

    #! Decrypts an archive
    /** The header is checked before a key is made, and the authentication code before anything is decrypted.

        @param data the encrypted archive
        @param password the password

        @return the archive

        @throw TAR-ENCRYPTION-FORMAT-ERROR the data is not in the format described in this class, or has more iterations
        than @ref MaxIterations
        @throw DECRYPT-ERROR the password is wrong, or the encrypted archive was changed
    */
    static binary decryptArchive(binary data, string password) {
        binary magic = data.substr(0, 4);
        if (magic == OldMagic) {
            throw "TAR-ENCRYPTION-FORMAT-ERROR", "the archive was encrypted with a password by a development version "
                "of this module, in a format that is not supported; encrypt the original archive again";
        }
        if (magic != Magic) {
            throw "TAR-ENCRYPTION-FORMAT-ERROR", "the data is not an archive that was encrypted with a password";
        }
        if (data.size() < MinSize) {
            throw "TAR-ENCRYPTION-FORMAT-ERROR", sprintf("the encrypted archive is not complete: it has %d bytes, and "
                "the smallest one has %d", data.size(), MinSize);
        }
        int version = hextoint(data.substr(4, 1).toHex());
        if (version != FormatVersion) {
            throw "TAR-ENCRYPTION-FORMAT-ERROR", sprintf("the encrypted archive has version %d of the format; only "
                "version %d is supported", version, FormatVersion);
        }
        int iterations = hextoint(data.substr(5, 4).toHex());
        if (iterations < 1 || iterations > MaxIterations) {
            throw "TAR-ENCRYPTION-FORMAT-ERROR", sprintf("the encrypted archive has %d iterations for the key; from 1 "
                "to %d are supported", iterations, MaxIterations);
        }
        binary salt = data.substr(9, SaltSize);
        binary iv = data.substr(9 + SaltSize, IVSize);
        int content_end = data.size() - CodeSize;
        hash<auto> derived = getKeys(password, salt, iterations);
        binary code = hmac("sha256", data.substr(0, content_end), derived.code);
        # the codes are compared through an HMAC with a new random key, so that the time that the comparison takes says
        # nothing about the right code
        binary once = get_random_bytes(KeySize);
        if (hmac("sha256", code, once) != hmac("sha256", data.substr(content_end), once)) {
            throw "DECRYPT-ERROR", "the password is wrong, or the encrypted archive was changed";
        }
        return decrypt_to_binary(Cipher, data.substr(HeaderSize, content_end - HeaderSize), derived.cipher, iv);
    }

    #! Returns the keys for the cipher and for the authentication code
    private:internal static hash<auto> getKeys(string password, binary salt, int iterations) {
        binary derived = pbkdf2("sha256", convert_encoding(password, "UTF-8"), salt, iterations, KeySize * 2);
        return {
            "cipher": derived.substr(0, KeySize),
            "code": derived.substr(KeySize),
        };
    }
}
}
