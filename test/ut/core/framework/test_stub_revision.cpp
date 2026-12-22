/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * ------------------------------------------------------------------------- */

#include <gtest/gtest.h>

#include "command.h"
#include "utility/elf_loader.h"
#include "utility/macros.h"
#include "utility/serializer.h"

using namespace Sanitizer;

namespace {

std::string CheckRevisionSections(const std::vector<std::string> &names, StubRevisionWarnings *warnings = nullptr)
{
    Elf64_Ehdr header{};
    std::copy_n(ELFMAG, SELFMAG, header.e_ident);
    header.e_ident[EI_CLASS] = ELFCLASS64;
    header.e_ident[EI_DATA] = ELFDATA2LSB;
    header.e_shoff = sizeof(header);
    header.e_shentsize = sizeof(Elf64_Shdr);
    header.e_shnum = names.size() + 1;
    header.e_shstrndx = 0;

    std::string strings(1, '\0');
    std::vector<Elf64_Shdr> sections(header.e_shnum);
    sections[0].sh_offset = sizeof(header) + sections.size() * sizeof(Elf64_Shdr);
    for (std::size_t i = 0; i < names.size(); ++i) {
        sections[i + 1].sh_name = strings.size();
        strings += names[i] + '\0';
    }
    sections[0].sh_size = strings.size();
    std::string binary = Serialize(header);
    for (const auto &section : sections) {
        binary += Serialize(section);
    }
    binary += strings;
    auto buffer = BinaryBuffer::FromVector(std::make_shared<const std::vector<char>>(binary.begin(), binary.end()));
    ElfLoader loader;
    if (!loader.FromBuffer(buffer)) {
        ADD_FAILURE() << "Failed to load revision test ELF";
        return {};
    }
    StubRevisionWarnings localWarnings;
    testing::internal::CaptureStdout();
    CheckStubRevision(loader.Load(), warnings == nullptr ? localWarnings : *warnings);
    return testing::internal::GetCapturedStdout();
}

} // namespace

TEST(StubRevision, matching_revision_expect_no_warning)
{
    EXPECT_TRUE(CheckRevisionSections({".mssanitizer." STRING(__MSSANITIZER_COMMIT_REVISION__)}).empty());
}

TEST(StubRevision, different_revision_expect_warning_with_both_versions)
{
    auto output = CheckRevisionSections({".mssanitizer.0123456789abcdef"});
    EXPECT_NE(output.find("WARNING: Sanitizer stub version mismatch"), std::string::npos);
    EXPECT_NE(output.find("0123456789abcdef"), std::string::npos);
    EXPECT_NE(output.find(STRING(__MSSANITIZER_COMMIT_REVISION__)), std::string::npos);
    EXPECT_NE(output.find("Recompile the operator"), std::string::npos);
}

TEST(StubRevision, mixed_revisions_expect_warning_even_with_matching_revision)
{
    auto output = CheckRevisionSections({".mssanitizer." STRING(__MSSANITIZER_COMMIT_REVISION__),
        ".mssanitizer.old_revision"});
    EXPECT_NE(output.find("old_revision"), std::string::npos);
}

TEST(StubRevision, no_revision_section_expect_no_warning)
{
    EXPECT_TRUE(CheckRevisionSections({".text", ".mssanitizer_other", ".debug_info"}).empty());
}

TEST(StubRevision, empty_revision_expect_warning)
{
    EXPECT_NE(CheckRevisionSections({".mssanitizer."}).find("version mismatch"), std::string::npos);
}

TEST(StubRevision, legacy_instrumented_kernel_expect_unavailable_version_warning)
{
    auto output = CheckRevisionSections({".init_array_sanitizer_file_mapping"});
    EXPECT_NE(output.find("stub version is unavailable"), std::string::npos);
    EXPECT_NE(output.find(STRING(__MSSANITIZER_COMMIT_REVISION__)), std::string::npos);
}

TEST(StubRevision, revision_warning_expect_only_printable_bounded_text)
{
    std::string revision(80, 'a');
    revision[0] = '\x01';
    auto output = CheckRevisionSections({".mssanitizer." + revision});
    EXPECT_EQ(output.find('\x01'), std::string::npos);
    EXPECT_NE(output.find("operator stub ?" + std::string(63, 'a') + "..., tool "), std::string::npos);
}

TEST(StubRevision, repeated_kernels_expect_once_per_warning_in_execution)
{
    const std::vector<std::string> first = {".mssanitizer.first_revision"};
    const std::vector<std::string> second = {".mssanitizer.second_revision"};
    const std::vector<std::string> legacy = {".init_array_sanitizer_file_mapping"};
    StubRevisionWarnings warnings;
    EXPECT_NE(CheckRevisionSections(first, &warnings).find("first_revision"), std::string::npos);
    EXPECT_TRUE(CheckRevisionSections(first, &warnings).empty());
    EXPECT_NE(CheckRevisionSections(second, &warnings).find("second_revision"), std::string::npos);
    EXPECT_TRUE(CheckRevisionSections(first, &warnings).empty());
    EXPECT_NE(CheckRevisionSections(legacy, &warnings).find("version is unavailable"), std::string::npos);
    EXPECT_TRUE(CheckRevisionSections(legacy, &warnings).empty());
    EXPECT_NE(CheckRevisionSections(first).find("first_revision"), std::string::npos);
}

TEST(StubRevision, many_mismatched_sections_expect_bounded_samples_and_summary)
{
    std::vector<std::string> sections;
    for (int i = 0; i < 8; ++i) {
        sections.push_back(".mssanitizer.rev_" + std::to_string(i));
    }
    auto output = CheckRevisionSections(sections);
    std::size_t mismatchLines = 0;
    std::size_t pos = 0;
    while ((pos = output.find("Sanitizer stub version mismatch:", pos)) != std::string::npos) {
        ++mismatchLines;
        pos += 1;
    }
    EXPECT_EQ(mismatchLines, 3U);
    EXPECT_NE(output.find("Additional 5 mismatched sanitizer stub version section(s) omitted (total 8)."),
        std::string::npos);
}

TEST(StubRevision, non_whitelist_chars_in_revision_expect_sanitized)
{
    auto output = CheckRevisionSections({".mssanitizer.rev\x1b[2J a/b"});
    EXPECT_EQ(output.find('\x1b'), std::string::npos);
    EXPECT_NE(output.find("operator stub rev??2J?a?b, tool "), std::string::npos);
}

TEST(StubRevision, global_warning_cap_expect_bounded_output)
{
    StubRevisionWarnings warnings;
    testing::internal::CaptureStdout();
    for (int i = 0; i < 80; ++i) {
        warnings.Warn("distinct warning " + std::to_string(i));
    }
    auto output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("distinct warning 0"), std::string::npos);
    EXPECT_NE(output.find("distinct warning 63"), std::string::npos);
    EXPECT_EQ(output.find("distinct warning 64"), std::string::npos);
    EXPECT_EQ(output.find("distinct warning 79"), std::string::npos);
    std::size_t noticeCount = 0;
    std::size_t pos = 0;
    while ((pos = output.find("Too many distinct sanitizer stub version warnings", pos)) != std::string::npos) {
        ++noticeCount;
        pos += 1;
    }
    EXPECT_EQ(noticeCount, 1U);
}

TEST(StubRevision, string_macro_expect_expand_before_stringizing)
{
#define STUB_REVISION_TEST 012345abcdef
    EXPECT_STREQ(STRING(STUB_REVISION_TEST), "012345abcdef");
#undef STUB_REVISION_TEST
}
