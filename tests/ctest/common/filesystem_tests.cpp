// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "common/FileSystem.h"
#include "common/Path.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <array>

#ifdef __linux__

static std::optional<std::string> create_test_directory()
{
	for (u16 i = 0; i < UINT16_MAX; i++)
	{
		std::string path = std::string("/tmp/pcsx2_filesystem_test_") + std::to_string(i);
		if (!FileSystem::DirectoryExists(path.c_str()))
		{
			if (!FileSystem::CreateDirectoryPath(path.c_str(), false))
				break;

			return path;
		}
	}

	return std::nullopt;
}

TEST(FileSystem, RecursiveDeleteDirectoryDontFollowSymbolicLinks)
{
	// Find a suitable location to write some test files.
	std::optional<std::string> test_dir = create_test_directory();
	ASSERT_TRUE(test_dir.has_value());

	// Create a target directory containing a file that shouldn't be deleted.
	std::string target_dir = Path::Combine(*test_dir, "target_dir");
	ASSERT_TRUE(FileSystem::CreateDirectoryPath(target_dir.c_str(), false));
	std::string file_path = Path::Combine(target_dir, "file.txt");
	ASSERT_TRUE(FileSystem::WriteStringToFile(file_path.c_str(), "Lorem ipsum!"));

	// Create a directory containing a symlink to the target directory.
	std::string dir_to_delete = Path::Combine(*test_dir, "dir_to_delete");
	ASSERT_TRUE(FileSystem::CreateDirectoryPath(dir_to_delete.c_str(), false));
	std::string symlink_path = Path::Combine(dir_to_delete, "link");
	ASSERT_TRUE(FileSystem::CreateSymLink(symlink_path.c_str(), target_dir.c_str()));

	// Delete the directory containing the symlink.
	ASSERT_TRUE(dir_to_delete.starts_with("/tmp/pcsx2_filesystem_test_"));
	ASSERT_TRUE(FileSystem::RecursiveDeleteDirectory(dir_to_delete.c_str()));

	// Make sure the file in the target directory didn't get deleted.
	ASSERT_TRUE(FileSystem::FileExists(file_path.c_str()));

	// Clean up.
	ASSERT_TRUE(FileSystem::DeleteFilePath(file_path.c_str()));
	ASSERT_TRUE(FileSystem::DeleteDirectory(target_dir.c_str()));
	ASSERT_TRUE(FileSystem::DeleteDirectory(test_dir->c_str()));
}

TEST(FileSystem, MapsAndUnmapsBinaryFiles)
{
	std::optional<std::string> test_dir = create_test_directory();
	ASSERT_TRUE(test_dir.has_value());

	const std::array<u8, 5> contents = {0x00, 0x01, 0x7f, 0x80, 0xff};
	const std::string file_path = Path::Combine(*test_dir, "mapped.bin");
	ASSERT_TRUE(FileSystem::WriteBinaryFile(file_path.c_str(), contents.data(), contents.size()));

	const std::span<const u8> mapped = FileSystem::MapBinaryFileForRead(file_path.c_str());
	ASSERT_EQ(mapped.size(), contents.size());
	EXPECT_TRUE(std::equal(mapped.begin(), mapped.end(), contents.begin()));
	FileSystem::UnmapFile(mapped);

	ASSERT_TRUE(FileSystem::DeleteFilePath(file_path.c_str()));
	ASSERT_TRUE(FileSystem::DeleteDirectory(test_dir->c_str()));
}

TEST(FileSystem, RenamePathReplacesExistingFile)
{
	std::optional<std::string> test_dir = create_test_directory();
	ASSERT_TRUE(test_dir.has_value());

	const std::string source_path = Path::Combine(*test_dir, "source.txt");
	const std::string destination_path = Path::Combine(*test_dir, "destination.txt");
	ASSERT_TRUE(FileSystem::WriteStringToFile(source_path.c_str(), "source"));
	ASSERT_TRUE(FileSystem::WriteStringToFile(destination_path.c_str(), "destination"));

	ASSERT_TRUE(FileSystem::RenamePath(source_path.c_str(), destination_path.c_str()));
	EXPECT_FALSE(FileSystem::FileExists(source_path.c_str()));
	const std::optional<std::string> contents = FileSystem::ReadFileToString(destination_path.c_str());
	ASSERT_TRUE(contents.has_value());
	EXPECT_EQ(*contents, "source");

	ASSERT_TRUE(FileSystem::DeleteFilePath(destination_path.c_str()));
	ASSERT_TRUE(FileSystem::DeleteDirectory(test_dir->c_str()));
}

#endif

#ifndef _WIN32

#include <filesystem>
#include <unistd.h>

// Proves the lookup only where case matters: run it with TMPDIR on a case-sensitive volume.
TEST(FileSystem, ResolvePathIgnoringCaseFindsHostFiles)
{
	namespace fs = std::filesystem;
	const fs::path dir = fs::temp_directory_path() / ("pcsx2_case_test_" + std::to_string(::getpid()));
	const std::string root = (dir / "hostfs").string();
	fs::create_directories(dir / "hostfs" / "ASSETS" / "Resources");
	ASSERT_TRUE(FileSystem::WriteStringToFile((dir / "hostfs" / "ASSETS" / "Resources" / "car.dat").c_str(), "car"));

	const std::string asked = root + "/assets/resources/CAR.DAT";
	EXPECT_EQ(FileSystem::ReadFileToString(FileSystem::ResolvePathIgnoringCase(root, asked).c_str()), "car");

	EXPECT_FALSE(FileSystem::FileExists(FileSystem::ResolvePathIgnoringCase(root, root + "/assets/missing.dat").c_str()));

	const std::string created = FileSystem::ResolvePathIgnoringCase(root, root + "/assets/resources/new.sav");
	ASSERT_TRUE(FileSystem::WriteStringToFile(created.c_str(), "save"));
	EXPECT_EQ(FileSystem::ReadFileToString((dir / "hostfs" / "ASSETS" / "Resources" / "new.sav").c_str()), "save");

	// Never outside root, and the root itself is never renamed.
	EXPECT_EQ(FileSystem::ResolvePathIgnoringCase(root, dir.string() + "/HOSTFS/assets"), dir.string() + "/HOSTFS/assets");
	EXPECT_EQ(FileSystem::ResolvePathIgnoringCase(root, root + "2/assets"), root + "2/assets");

	fs::remove_all(dir);
}

// Linux opens a folder for reading, and then names a size that depends on the file system: on ext4 the largest there is.
TEST(FileSystem, AFolderIsNotReadAsAFile)
{
	const std::string folder = Path::Combine(testing::TempDir(), "armsx2_folder_read_as_file");
	ASSERT_TRUE(FileSystem::EnsureDirectoryExists(folder.c_str(), false));

	if (const auto fp = FileSystem::OpenManagedCFile(folder.c_str(), "rb"))
		ASSERT_LT(FileSystem::FSize64(fp.get()), 0);
	EXPECT_FALSE(FileSystem::ReadFileToString(folder.c_str()).has_value());
	EXPECT_FALSE(FileSystem::ReadBinaryFile(folder.c_str()).has_value());

	EXPECT_TRUE(FileSystem::DeleteDirectory(folder.c_str()));
}

// A card that is taken out leaves no folder, or an empty one. Its files are not there then, but were not deleted.
TEST(FileSystem, AFileIsOnlyAbsentFromAFolderThatCanBeRead)
{
	namespace fs = std::filesystem;
	const fs::path dir = fs::path(testing::TempDir()) / "armsx2_file_is_absent";
	fs::remove_all(dir);
	fs::create_directories(dir / "folder");
	const std::string folder = (dir / "folder").string();
	const std::string file = folder + "/file.ini";

	EXPECT_TRUE(FileSystem::DirectoryIsReadable(folder.c_str())) << "an empty folder";
	EXPECT_TRUE(FileSystem::FileIsAbsent(file.c_str()));
	EXPECT_TRUE(FileSystem::FileIsAbsent("no_such_file_beside_the_test.ini"));
	EXPECT_FALSE(FileSystem::FileIsAbsent(""));
	EXPECT_FALSE(FileSystem::FileIsAbsent((folder + "/gone/file.ini").c_str()));
	EXPECT_FALSE(FileSystem::FileIsAbsent("content://some.provider/tree/file.ini"));

	ASSERT_TRUE(FileSystem::WriteStringToFile(file.c_str(), "a"));
	EXPECT_FALSE(FileSystem::FileIsAbsent(file.c_str()));
	EXPECT_FALSE(FileSystem::DirectoryIsReadable(file.c_str()));
	EXPECT_FALSE(FileSystem::FileIsAbsent((file + "/file.ini").c_str())) << "below a file";
	fs::create_symlink(dir / "taken_out", folder + "/link.ini");
	EXPECT_FALSE(FileSystem::FileIsAbsent((folder + "/link.ini").c_str())) << "a link that leads nowhere";

	fs::permissions(folder, fs::perms::owner_exec); // files can be opened, but not listed
	if (!FileSystem::DirectoryIsReadable(folder.c_str())) // root can still list them
		EXPECT_FALSE(FileSystem::FileIsAbsent((folder + "/other.ini").c_str()));
	fs::permissions(folder, fs::perms::owner_all);
	fs::remove_all(dir);
}

#endif
