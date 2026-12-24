#include "debugger/media/sectorwrite.h"
#include <common/filehelper.h>
#include <common/stringhelper.h>
#include <emulator/emulator.h>
#include <emulator/emulatorcontext.h>
#include <emulator/io/fdc/diskimage.h>
#include <emulator/io/fdc/trdoscatalog.h>
#include <emulator/media/floppyformats.h>
#include <emulator/io/storage/fs/diskfs.h>
#include <emulator/io/fdc/fdd.h>
#include <emulator/io/fdc/wd1793.h>
#include <emulator/platform.h>

#include <cctype>
#include <iomanip>
#include <sstream>

#include "cli-processor.h"
#include "common/timehelper.h"


/// region <Disk Control Commands>

void CLIProcessor::HandleDisk(const ClientSession& session, const std::vector<std::string>& args)
{
    // Get the selected emulator
    auto emulator = GetSelectedEmulator(session);
    if (!emulator)
    {
        session.SendResponse(std::string("Error: No emulator selected.") + NEWLINE);
        return;
    }

    // Get emulator context
    EmulatorContext* context = emulator->GetContext();
    if (!context)
    {
        session.SendResponse(std::string("Error: Unable to access emulator context.") + NEWLINE);
        return;
    }

    // If no arguments, show drive list
    if (args.empty())
    {
        HandleDiskList(session, context);
        return;
    }

    std::string subcommand = args[0];
    std::transform(subcommand.begin(), subcommand.end(), subcommand.begin(), ::tolower);

    // Dispatch to subcommand handlers
    if (subcommand == "insert")
    {
        HandleDiskInsert(session, emulator, context, args);
    }
    else if (subcommand == "eject")
    {
        HandleDiskEject(session, emulator, context, args);
    }
    else if (subcommand == "info")
    {
        HandleDiskInfo(session, context, args);
    }
    else if (subcommand == "list")
    {
        HandleDiskList(session, context);
    }
    else if (subcommand == "sector")
    {
        HandleDiskSector(session, context, args);
    }
    else if (subcommand == "write")
    {
        HandleDiskWrite(session, emulator, args);
    }
    else if (subcommand == "track")
    {
        HandleDiskTrack(session, context, args);
    }
    else if (subcommand == "sysinfo")
    {
        HandleDiskSysinfo(session, context, args);
    }
    else if (subcommand == "catalog" || subcommand == "dir")
    {
        HandleDiskCatalog(session, context, args);
    }
    else if (subcommand == "create")
    {
        HandleDiskCreate(session, emulator, context, args);
    }
    else if (subcommand == "help")
    {
        std::stringstream ss;
        ss << "Usage: disk <subcommand> [args]" << NEWLINE;
        ss << NEWLINE;
        ss << "Subcommands:" << NEWLINE;
        ss << "  insert <drive> <file>  - Insert disk image" << NEWLINE;
        ss << "  eject <drive>          - Eject disk" << NEWLINE;
        ss << "  create <drv> [c] [s] [fmt] - Create blank disk (fmt: auto/unformatted/plus3)" << NEWLINE;
        ss << "  info <drive>           - Show drive status" << NEWLINE;
        ss << "  list                   - List all drives" << NEWLINE;
        ss << "  sector <drv> <c> <s> <n> - Read sector" << NEWLINE;
        ss << "  track <drv> <c> <s>    - Read track" << NEWLINE;
        ss << "  sysinfo [drv]          - TR-DOS system info" << NEWLINE;
        ss << "  catalog [drv]          - File listing" << NEWLINE;
        ss << NEWLINE;
        ss << "Drive: A-D or 0-3" << NEWLINE;
        session.SendResponse(ss.str());
    }
    else
    {
        session.SendResponse(std::string("Error: Unknown subcommand '") + args[0] + "'" + NEWLINE +
                             "Use 'disk help' to see available subcommands." + NEWLINE);
    }
}

uint8_t CLIProcessor::ParseDriveParameter(const std::string& driveStr, std::string& errorMsg)
{
    if (driveStr.empty())
    {
        errorMsg = "Missing drive parameter";
        return 0xFF;  // Invalid marker
    }

    // Accept: A, B, C, D or 0, 1, 2, 3
    if (driveStr == "A" || driveStr == "a" || driveStr == "0")
        return 0;
    if (driveStr == "B" || driveStr == "b" || driveStr == "1")
        return 1;
    if (driveStr == "C" || driveStr == "c" || driveStr == "2")
        return 2;
    if (driveStr == "D" || driveStr == "d" || driveStr == "3")
        return 3;

    errorMsg = "Invalid drive: " + driveStr + " (use A-D or 0-3)";
    return 0xFF;  // Invalid marker
}

void CLIProcessor::HandleDiskInsert(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                                    EmulatorContext* /*context*/, const std::vector<std::string>& args)
{
    if (args.size() < 3)
    {
        session.SendResponse(std::string("Error: Missing arguments") + NEWLINE + "Usage: disk insert <drive> <file> [autostart [48|128]]" +
                             NEWLINE);
        return;
    }

    // Parse drive
    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    std::string filepath = args[2];

    // Optional trailing "autostart": quick-reset into TR-DOS and run the disk (drive A only - a TR-DOS/
    // Beta 128 hardware convention, not a missing feature; requesting it for another drive is now a hard
    // error via AutostartDisk() itself, not silently ignored)
    const bool autostart = args.size() > 3 && (args[3] == "autostart" || args[3] == "--autostart");
    // An MGT disk on the +D: the BASIC of the reset after "autostart" (48 / 128; the core refuses anything else)
    const std::string basic = autostart && args.size() > 4 ? args[4] : std::string();

    std::string autostartNote;
    std::string errorMessage;
    bool success;
    if (autostart)
    {
        Emulator::DiskAutostartResult result = emulator->AutostartDisk(filepath, drive, basic);
        success = result.mounted;
        errorMessage = result.message;
        autostartNote = std::string(" (") + result.message + ")";
        if (!result.plan.empty())
            autostartNote += " plan " + result.plan + ", " + result.basic + " BASIC";
    }
    else
    {
        success = emulator->LoadDisk(filepath, drive, &errorMessage);
    }

    if (success)
    {
        session.SendResponse(std::string("Disk inserted in drive ") + static_cast<char>('A' + drive) + ": " + filepath +
                             autostartNote + NEWLINE);
    }
    else
    {
        session.SendResponse(std::string("Error: Failed to insert disk: ") + filepath + " - " + errorMessage + NEWLINE);
    }
}

void CLIProcessor::HandleDiskEject(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                                   EmulatorContext* context, const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Error: Missing drive parameter") + NEWLINE + "Usage: disk eject <drive>" +
                             NEWLINE);
        return;
    }

    // Parse drive
    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    if (!context->coreState.diskDrives[drive])
    {
        session.SendResponse(std::string("Error: Drive ") + static_cast<char>('A' + drive) + " not available" +
                             NEWLINE);
        return;
    }

    // The media manager frees the disk; unsaved writes are dropped as before
    std::string error;
    if (!emulator->EjectDisk(drive, /*force*/ true, &error))
    {
        session.SendResponse(std::string("Error: ") + error + NEWLINE);
        return;
    }

    session.SendResponse(std::string("Disk ejected from drive ") + static_cast<char>('A' + drive) + NEWLINE);
}

void CLIProcessor::HandleDiskInfo(const ClientSession& session, EmulatorContext* context,
                                  const std::vector<std::string>& args)
{
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Error: Missing drive parameter") + NEWLINE + "Usage: disk info <drive>" +
                             NEWLINE);
        return;
    }

    // Parse drive
    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    std::stringstream ss;
    ss << "Drive " << static_cast<char>('A' + drive) << ":" << NEWLINE;
    ss << "==========" << NEWLINE;
    ss << NEWLINE;

    if (!context->coreState.diskDrives[drive])
    {
        ss << "Status: Drive not available" << NEWLINE;
    }
    else
    {
        FDD* fdd = context->coreState.diskDrives[drive];

        if (!fdd->isDiskInserted())
        {
            ss << "Status: No disk inserted" << NEWLINE;
        }
        else
        {
            ss << "Status: Disk inserted" << NEWLINE;
            ss << "File: " << context->coreState.diskFilePaths[drive] << NEWLINE;
            ss << "Write Protected: " << (fdd->isWriteProtect() ? "Yes" : "No") << NEWLINE;
        }
    }

    session.SendResponse(ss.str());
}

/// region <Disk Inspection Commands>

void CLIProcessor::HandleDiskList(const ClientSession& session, EmulatorContext* context)
{
    std::stringstream ss;
    ss << "Disk Drives:" << NEWLINE;
    ss << "============" << NEWLINE;

    for (int i = 0; i < 4; i++)
    {
        char driveLetter = 'A' + i;
        ss << "  " << driveLetter << ": ";

        if (!context->coreState.diskDrives[i])
        {
            ss << "(not available)";
        }
        else
        {
            FDD* fdd = context->coreState.diskDrives[i];
            if (!fdd->isDiskInserted())
            {
                ss << "(empty)";
            }
            else
            {
                ss << context->coreState.diskFilePaths[i];
                if (fdd->isWriteProtect())
                    ss << " [WP]";
            }
        }
        ss << NEWLINE;
    }

    session.SendResponse(ss.str());
}

// disk write <drive> <cyl> <side> <sec> <hex...> [--offset N]: a debugger's write into the sector's data field
// (core SectorWrite, the WebAPI PUT /disk/{drive}/sector/...)
void CLIProcessor::HandleDiskWrite(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                                   const std::vector<std::string>& args)
{
    const std::string usage = "Usage: disk write <drive> <cyl> <side> <sec> <hex> [--offset N]";
    std::vector<std::string> rest;
    uint32_t offset = 0;
    for (size_t i = 5; i < args.size(); ++i)
    {
        if (args[i] == "--offset" && i + 1 < args.size())
        {
            try
            {
                offset = static_cast<uint32_t>(std::stoul(args[++i], nullptr, 0));
            }
            catch (const std::exception&)
            {
                session.SendResponse(usage + NEWLINE);
                return;
            }
        }
        else
            rest.push_back(args[i]);
    }
    if (args.size() < 6 || rest.empty())
    {
        session.SendResponse(usage + NEWLINE);
        return;
    }
    std::string error;
    uint8_t drive = 0;
    if (!SectorWrite::ParseDrive(args[1], drive, error))
    {
        session.SendResponse("Error: " + error + NEWLINE);
        return;
    }
    int cylinder = 0, side = 0, sector = 0;
    try
    {
        cylinder = std::stoi(args[2]);
        side = std::stoi(args[3]);
        sector = std::stoi(args[4]);
    }
    catch (const std::exception&)
    {
        session.SendResponse(usage + NEWLINE);
        return;
    }
    std::string hex;
    for (const std::string& part : rest)
        hex += part;
    std::vector<uint8_t> bytes;
    if (!SectorWrite::ParseHex(hex, bytes, error))
    {
        session.SendResponse("Error: " + error + NEWLINE);
        return;
    }
    const SectorWrite::Result result =
        SectorWrite::Write(emulator.get(), drive, cylinder, side, sector, offset, bytes, "cli");
    if (!result.ok)
    {
        session.SendResponse("Error: " + result.error + NEWLINE);
        return;
    }
    std::ostringstream ss;
    ss << "Wrote " << bytes.size() << " byte(s) to " << static_cast<char>('A' + drive) << ": cylinder " << cylinder
       << ", side " << side << ", sector " << sector << " at offset " << offset << " (" << result.sectorSize
       << "-byte sector, " << result.moment << ")" << NEWLINE;
    session.SendResponse(ss.str());
}

void CLIProcessor::HandleDiskSector(const ClientSession& session, EmulatorContext* context,
                                    const std::vector<std::string>& args)
{
    // disk sector <drive> <cyl> <side> <sec>
    if (args.size() < 5)
    {
        session.SendResponse(std::string("Usage: disk sector <drive> <cyl> <side> <sec>") + NEWLINE);
        return;
    }

    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    int cylinder = std::stoi(args[2]);
    int side = std::stoi(args[3]);
    int sector = std::stoi(args[4]) - 1;  // Convert to 0-indexed

    if (cylinder < 0 || cylinder >= 80 || side < 0 || side > 1 || sector < 0)
    {
        session.SendResponse(std::string("Error: Invalid cylinder/side/sector") + NEWLINE);
        return;
    }

    FDD* fdd = context->coreState.diskDrives[drive];
    if (!fdd || !fdd->isDiskInserted())
    {
        session.SendResponse(std::string("Error: No disk in drive ") + static_cast<char>('A' + drive) + NEWLINE);
        return;
    }

    // A copy of its own: the emulation thread may reshape or release the drive's image meanwhile (FDD::SnapshotDisk)
    std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();
    DiskImage* diskImage = snapshot.get();
    if (!diskImage)
    {
        session.SendResponse(std::string("Error: Cannot access disk image") + NEWLINE);
        return;
    }

    DiskImage::Track* track = diskImage->getTrackForCylinderAndSide(cylinder, side);
    if (!track)
    {
        session.SendResponse(std::string("Error: Track not found") + NEWLINE);
        return;
    }

    // Sector is addressed by its ID number (sector + 1), whatever the physical interleave
    DiskImage::Sector* rawSector = track->getSector(static_cast<uint8_t>(sector));
    if (!rawSector)
    {
        session.SendResponse(std::string("Error: Sector not found") + NEWLINE);
        return;
    }
    if (!rawSector->hasData)
    {
        session.SendResponse(std::string("Error: Sector has no data field") + NEWLINE);
        return;
    }

    std::stringstream ss;
    ss << "Sector " << (sector + 1) << " @ Track " << cylinder << "/" << side << " (" << rawSector->dataSize << " bytes):" << NEWLINE;
    ss << "  Address Mark: C=" << (int)rawSector->id->cylinder
       << " H=" << (int)rawSector->id->head << " R=" << (int)rawSector->id->sector
       << " N=" << (int)rawSector->id->sector_size << NEWLINE;
    ss << "  ID CRC: " << StringHelper::ToHex(rawSector->id->id_crc)
       << (rawSector->isIDCRCValid() ? " (OK)" : " (BAD)") << NEWLINE;
    ss << "  Data CRC: " << StringHelper::ToHex(rawSector->dataCRC())
       << (rawSector->isDataCRCValid() ? " (OK)" : " (BAD)") << (rawSector->deleted ? "  [deleted data mark]" : "") << NEWLINE;
    ss << "  Data:" << NEWLINE;

    // Hex dump (first 128 bytes)
    for (int row = 0; row < 8; row++)
    {
        ss << "    " << StringHelper::ToHex((uint8_t)(row * 16)) << ": ";
        for (int col = 0; col < 16; col++)
        {
            ss << StringHelper::ToHex(rawSector->data[row * 16 + col]) << " ";
        }
        ss << NEWLINE;
    }
    ss << "    ..." << NEWLINE;

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleDiskTrack(const ClientSession& session, EmulatorContext* context,
                                   const std::vector<std::string>& args)
{
    // disk track <drive> <cyl> <side>
    if (args.size() < 4)
    {
        session.SendResponse(std::string("Usage: disk track <drive> <cyl> <side>") + NEWLINE);
        return;
    }

    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    int cylinder = std::stoi(args[2]);
    int side = std::stoi(args[3]);

    if (cylinder < 0 || cylinder >= 80 || side < 0 || side > 1)
    {
        session.SendResponse(std::string("Error: Invalid cylinder/side") + NEWLINE);
        return;
    }

    FDD* fdd = context->coreState.diskDrives[drive];
    if (!fdd || !fdd->isDiskInserted())
    {
        session.SendResponse(std::string("Error: No disk in drive ") + static_cast<char>('A' + drive) + NEWLINE);
        return;
    }

    // A copy of its own: the emulation thread may reshape or release the drive's image meanwhile (FDD::SnapshotDisk)
    std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();
    DiskImage* diskImage = snapshot.get();
    if (!diskImage)
    {
        session.SendResponse(std::string("Error: Cannot access disk image") + NEWLINE);
        return;
    }

    DiskImage::Track* track = diskImage->getTrackForCylinderAndSide(cylinder, side);
    if (!track)
    {
        session.SendResponse(std::string("Error: Track not found") + NEWLINE);
        return;
    }

    std::stringstream ss;
    ss << "Track " << cylinder << "/" << side << " (" << track->sectorCount() << " sectors, "
       << track->rawSize() << " bytes " << (track->encoding() == DiskImage::Encoding::MFM ? "MFM" : "FM") << "):" << NEWLINE;
    ss << "  Pos  C   H   R   N   Size  ID-CRC  Data-CRC  Offset" << NEWLINE;
    ss << "  ---  --  --  --  --  ----  ------  --------  ------" << NEWLINE;

    // Physical (stream) order - the sector number column shows the interleave
    for (size_t i = 0; i < track->sectorCount(); i++)
    {
        DiskImage::Sector* sec = track->getRawSector(i);
        if (sec)
        {
            ss << "  " << std::setw(3) << (i + 1) << "  " << std::setw(2) << (int)sec->id->cylinder << "  "
               << std::setw(2) << (int)sec->id->head << "  " << std::setw(2)
               << (int)sec->id->sector << "  " << std::setw(2) << (int)sec->id->sector_size
               << "  " << std::setw(4) << (sec->hasData ? (int)sec->dataSize : 0)
               << "  " << (sec->isIDCRCValid() ? "OK    " : "BAD   ") << "  "
               << (!sec->hasData ? "NONE  " : (sec->isDataCRCValid() ? "OK    " : "BAD   "))
               << (sec->deleted ? " DEL" : "    ")
               << "  " << std::setw(6) << sec->idamOffset << NEWLINE;
        }
    }

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleDiskSysinfo(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    // disk sysinfo [drive] - defaults to A
    uint8_t drive = 0;
    if (args.size() >= 2)
    {
        std::string errorMsg;
        drive = ParseDriveParameter(args[1], errorMsg);
        if (drive == 0xFF)
        {
            session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
            return;
        }
    }

    FDD* fdd = context->coreState.diskDrives[drive];
    if (!fdd || !fdd->isDiskInserted())
    {
        session.SendResponse(std::string("Error: No disk in drive ") + static_cast<char>('A' + drive) + NEWLINE);
        return;
    }

    // A copy of its own: the emulation thread may reshape or release the drive's image meanwhile (FDD::SnapshotDisk)
    std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();
    DiskImage* diskImage = snapshot.get();
    if (!diskImage)
    {
        session.SendResponse(std::string("Error: Cannot access disk image") + NEWLINE);
        return;
    }

    // Read sector 9 (0-indexed: 8) from track 0, side 0
    DiskImage::Track* track = diskImage->getTrackForCylinderAndSide(0, 0);
    if (!track)
    {
        session.SendResponse(std::string("Error: Cannot read system sector") + NEWLINE);
        return;
    }

    DiskImage::Sector* sector = track->getSector(8);  // Sector number 9
    if (!sector || !sector->hasData || sector->dataSize != TRD_SECTORS_SIZE_BYTES)
    {
        session.SendResponse(std::string("Error: System sector unavailable") + NEWLINE);
        return;
    }

    const uint8_t* data = sector->data;

    // Parse TR-DOS system sector
    uint8_t firstFreeSector = data[0xE1];
    uint8_t firstFreeTrack = data[0xE2];
    uint8_t diskType = data[0xE3];
    uint8_t fileCount = data[0xE4];
    uint16_t freeSectors = data[0xE5] | (data[0xE6] << 8);
    uint8_t signature = data[0xE7];

    // Label at offset 0xF5 (8 chars)
    std::string label((const char*)&data[0xF5], 8);
    // Trim trailing spaces
    while (!label.empty() && label.back() == ' ')
        label.pop_back();

    std::stringstream ss;
    ss << "TR-DOS System Info (Drive " << static_cast<char>('A' + drive) << "):" << NEWLINE;
    ss << "  Label: " << (label.empty() ? "(none)" : label) << NEWLINE;
    ss << "  Disk Type: " << StringHelper::ToHex(diskType);
    switch (diskType)
    {
        case 0x16:
            ss << " (80T DS)";
            break;
        case 0x17:
            ss << " (40T DS)";
            break;
        case 0x18:
            ss << " (80T SS)";
            break;
        case 0x19:
            ss << " (40T SS)";
            break;
        default:
            ss << " (unknown)";
            break;
    }
    ss << NEWLINE;
    ss << "  Files: " << (int)fileCount << NEWLINE;
    ss << "  Free: " << freeSectors << " sectors" << NEWLINE;
    ss << "  First Free: Track " << (int)firstFreeTrack << ", Sector " << (int)firstFreeSector << NEWLINE;
    ss << "  Signature: " << StringHelper::ToHex(signature);
    ss << (signature == 0x10 ? " (valid)" : " (INVALID)") << NEWLINE;

    session.SendResponse(ss.str());
}

void CLIProcessor::HandleDiskCatalog(const ClientSession& session, EmulatorContext* context,
                                     const std::vector<std::string>& args)
{
    // disk catalog [drive] - defaults to A
    uint8_t drive = 0;
    if (args.size() >= 2)
    {
        std::string errorMsg;
        drive = ParseDriveParameter(args[1], errorMsg);
        if (drive == 0xFF)
        {
            session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
            return;
        }
    }

    FDD* fdd = context->coreState.diskDrives[drive];
    if (!fdd || !fdd->isDiskInserted())
    {
        session.SendResponse(std::string("Error: No disk in drive ") + static_cast<char>('A' + drive) + NEWLINE);
        return;
    }

    // A copy of its own: the emulation thread may reshape or release the drive's image meanwhile (FDD::SnapshotDisk)
    std::unique_ptr<DiskImage> snapshot = fdd->SnapshotDisk();
    DiskImage* diskImage = snapshot.get();
    if (!diskImage)
    {
        session.SendResponse(std::string("Error: Cannot access disk image") + NEWLINE);
        return;
    }

    // The files of the disk's first file system (TR-DOS, +3DOS, iS-DOS, ATM CP/M, MB-02 / MB-01, MDOS, FAT): unreal-disk's DiskFs, as `media files`
    DiskFs fs(*diskImage);
    std::vector<DiskFsEntry> entries;
    std::string error;
    if (!fs.List("", "", true, entries, error))
    {
        session.SendResponse("Error: " + error + NEWLINE);
        return;
    }
    const DiskFsVolume& volume = fs.Volumes().front();
    const bool trdos = volume.fs == "trdos";

    std::stringstream ss;
    ss << "Disk Catalog (Drive " << static_cast<char>('A' + drive) << ", " << volume.system
       << (volume.label.empty() ? "" : " \"" + volume.label + "\"") << "):" << NEWLINE;
    if (trdos)
    {
        ss << "  Name      Ext  Size   Start" << NEWLINE;
        ss << "  --------  ---  -----  -----" << NEWLINE;
    }
    else
    {
        ss << "  Size      Start  Path" << NEWLINE;
        ss << "  --------  -----  ----" << NEWLINE;
    }

    int fileCount = 0;
    for (const DiskFsEntry& entry : entries)
    {
        if (trdos)
        {
            const std::string name = entry.name.substr(0, entry.name.rfind('.'));
            ss << "  " << std::left << std::setw(8) << name << "  " << entry.name.substr(entry.name.rfind('.') + 1) << "   "
               << std::right << std::setw(5) << entry.size << "  T" << std::setw(2) << entry.Field("track") << "/S"
               << entry.Field("sector") << NEWLINE;
        }
        else
        {
            std::ostringstream start;
            if (entry.start)
                start << "#" << std::hex << std::uppercase << entry.start;
            ss << "  " << std::left << std::setw(8) << (entry.directory ? std::string("<dir>") : std::to_string(entry.size)) << "  "
               << std::setw(5) << start.str() << "  " << entry.path << (entry.directory ? "/" : "") << NEWLINE;
        }
        if (!entry.directory)
            fileCount++;
    }

    if (entries.empty())
    {
        ss << "  (empty)" << NEWLINE;
    }
    else
    {
        ss << NEWLINE << "  " << fileCount << " file(s)" << NEWLINE;
    }
    for (const std::string& note : fs.Notes())
        ss << "  note: " << note << NEWLINE;

    session.SendResponse(ss.str());
}

/// endregion </Disk Inspection Commands>

/// region <Disk Create Command>

void CLIProcessor::HandleDiskCreate(const ClientSession& session, std::shared_ptr<Emulator> emulator,
                                    EmulatorContext* context, const std::vector<std::string>& args)
{
    (void)context;  // Emulator::CreateBlankDisk checks the drive itself
    if (args.size() < 2)
    {
        session.SendResponse(std::string("Error: Missing drive parameter") + NEWLINE +
                             "Usage: disk create <drive> [cylinders] [sides] [format]" + NEWLINE +
                             "  format: auto (plus3 on a +3, unformatted elsewhere), unformatted (raw), plus3, trdos" + NEWLINE +
                             "  " + BlankFloppySpec::GeometryHelp + " (default: the format's, 80/2 or 40/1)" + NEWLINE);
        return;
    }

    // Parse drive
    std::string errorMsg;
    uint8_t drive = ParseDriveParameter(args[1], errorMsg);
    if (drive == 0xFF)
    {
        session.SendResponse(std::string("Error: ") + errorMsg + NEWLINE);
        return;
    }

    // Numbers are cylinders, then sides; a word is the format
    Emulator::BlankDiskFormat format = Emulator::BlankDiskFormat::Auto;
    std::vector<int> numbers;
    for (size_t i = 2; i < args.size(); i++)
    {
        const std::string& arg = args[i];
        if (!arg.empty() && std::isdigit(static_cast<unsigned char>(arg[0])))
        {
            try
            {
                numbers.push_back(std::stoi(arg));
            }
            catch (...)
            {
                session.SendResponse(std::string("Error: Invalid number '") + arg + "'" + NEWLINE);
                return;
            }
        }
        else if (!Emulator::ParseBlankDiskFormat(arg, format))
        {
            session.SendResponse(std::string("Error: Unknown format '") + arg + "' (auto, unformatted, plus3, trdos)" + NEWLINE);
            return;
        }
    }
    const int cylinders = numbers.size() > 0 ? numbers[0] : 0;
    const int sides = numbers.size() > 1 ? numbers[1] : 0;
    if (numbers.size() > 2 || cylinders < 0 || cylinders > 255 || sides < 0 || sides > 255)
    {
        session.SendResponse(std::string("Error: expected ") + BlankFloppySpec::GeometryHelp + NEWLINE);
        return;
    }

    std::string createError;
    Emulator::BlankDiskResult created;
    if (!emulator || !emulator->CreateBlankDisk(drive, format, static_cast<uint8_t>(cylinders),
                                                static_cast<uint8_t>(sides), &createError, &created))
    {
        session.SendResponse(std::string("Error: ") + (emulator ? createError : std::string("No emulator")) + NEWLINE);
        return;
    }

    std::stringstream ss;
    ss << "Created blank disk in drive " << static_cast<char>('A' + drive) << NEWLINE;
    ss << "  Format: " << Emulator::BlankDiskFormatName(created.format) << NEWLINE;
    ss << "  Cylinders: " << (int)created.cylinders << NEWLINE;
    ss << "  Sides: " << (int)created.sides << NEWLINE;
    ss << (created.format == Emulator::BlankDiskFormat::Plus3   ? "  Ready for +3DOS"
           : created.format == Emulator::BlankDiskFormat::Trdos ? "  Formatted for TR-DOS"
                                                                : "  Ready for FORMAT")
       << NEWLINE;
    session.SendResponse(ss.str());
}

/// endregion </Disk Create Command>

/// endregion </Disk Control Commands>
