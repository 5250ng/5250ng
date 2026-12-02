// 5250ng - A modern IBM TN5250 terminal emulator                                                                                                                                                            
// Copyright (C) 2025-2026 Remi GASCOU (Podalirius)                                                                                                                                                          
//                                                                                                                                                                                                           
// This program is free software: you can redistribute it and/or modify                                                                                                                                      
// it under the terms of the GNU General Public License as published by                                                                                                                                      
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.                                                                                                                                                                       
//                                                                                                                                                                                                           
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

#pragma once

#include "sign_on_options.h"

#include "core/codepage.h"
#include <QByteArray>
#include <QString>
#include <cstdint>

namespace tn5250::client {

// RFC 4777 IBMRSEED password encryption for TN5250E
// Implements password substitution for QPWDLVL 0–4.
class IBMRSeed {
  public:
    // Encrypt password per RFC 4777 Section 5 (DES method)
    // Returns the 8-byte PW_SUB value, or empty on failure
    static QByteArray encryptPassword(const QString &userId,
                                      const QString &password,
                                      const QByteArray &serverSeed,
                                      const QByteArray &clientSeed);

    // Overload using an explicit code page (thread-safe, no global state)
    static QByteArray encryptPassword(const QString &userId,
                                      const QString &password,
                                      const QByteArray &serverSeed,
                                      const QByteArray &clientSeed,
                                      const core::CodePage &cp);

    static QByteArray substitutePassword(PasswordSubstitute method, const QString &userId,
                                         const QString &password, const QByteArray &serverSeed,
                                         const QByteArray &clientSeed, const core::CodePage &cp);

    // PW_TOKEN, steps 1-4 of the substitute: DES of the user ID keyed by
    // the shifted password. Both arguments are 10 EBCDIC bytes, blank
    // (0x40) padded. A 9-10 character user ID is folded into 8 bytes, and
    // a 9-10 character password gives the XOR of two tokens, one per
    // password half (JTOpen AS400ImplRemote.generateToken).
    static QByteArray passwordToken(const QByteArray &userId10, const QByteArray &password10);

    // Generate a random 8-byte client seed
    static QByteArray generateClientSeed();

    // Escape binary data for RFC 1572 NEW_ENVIRON subnegotiation
    // Bytes 0x00 (VAR), 0x01 (VALUE), 0x02 (ESC) and 0x03 (USERVAR) are
    // prefixed with ESC (0x02); 0xFF (IAC) is doubled (RFC 855)
    static QByteArray escapeNewEnviron(const QByteArray &data);

  private:
    // Step 1: Convert password to 10-byte EBCDIC uppercase, padded with 0x40
    static QByteArray padPasswordEBCDIC(const QString &password);
    static QByteArray padPasswordEBCDIC(const QString &password, const core::CodePage &cp);

    // Step 2: XOR each byte with 0x55
    static QByteArray xorWith55(const QByteArray &data);

    // Step 3: Left-shift entire 8-byte value by 1 bit
    static QByteArray leftShift1(const QByteArray &data);

    // Step 4: DES-ECB encrypt (key=shifted password, plaintext=padded userID)
    static QByteArray desEcbEncrypt(const QByteArray &key,
                                    const QByteArray &plaintext);

    // Step 7: DES-CBC encrypt 40-byte block
    static QByteArray desCbcEncrypt(const QByteArray &key,
                                    const QByteArray &iv,
                                    const QByteArray &plaintext);

    // Pad user ID to 8 bytes EBCDIC uppercase
    static QByteArray padUserIdEBCDIC(const QString &userId, int len);
    static QByteArray padUserIdEBCDIC(const QString &userId, int len, const core::CodePage &cp);

    // Big-endian 8-byte addition: a + b
    static QByteArray addBigEndian8(const QByteArray &a, const QByteArray &b);
};

} // namespace tn5250::client
