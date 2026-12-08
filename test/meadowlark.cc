#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include <zlib.h>

#include "meadowlark/meadowlark.h"
#include "meadowlark/metadata.h"
#include "meadowlark/tf-idf_forager.h"
#include "meadowlark/tf-idf_stats.h"
#include "src/cottontail.h"

TEST(Meadowlark, ClassifyManagedFiles) {
  using namespace cottontail::meadowlark;
  auto check = [](const std::string &name, const std::string &bytes,
                  InputType expected) {
    std::ofstream(name, std::ios::binary) << bytes;
    std::string error;
    EXPECT_EQ(classify(name, &error), expected) << name;
    EXPECT_EQ(error.empty(), expected != InputType::NONE) << name << " " << error;
    std::filesystem::remove(name);
  };
  check("sample.JSONL", "{incomplete", InputType::JSONL);
  check("sample.tsv", "one column", InputType::TSV);
  check("sample.cc", "int value;", InputType::CODE);
  check("sample.JSON", "{\n}", InputType::JSON);
  check("sample", "", InputType::TEXT);
  check("sample.txt", std::string("a\0b", 3), InputType::TEXT);
  check("sample.docx", "ordinary text", InputType::NONE);
  check("sample.py", "%PDF-1.4", InputType::NONE);
  check("sample.tsv", "\xed\xa0\x80", InputType::NONE);
  std::string prefix(8190, 'a');
  check("sample.txt", prefix + "\xf0\x9f\x80\x80", InputType::TEXT);
  check("sample.txt", prefix + "\xf0\xff", InputType::NONE);
  std::string error;
  EXPECT_EQ(classify("absent.PDF", &error), InputType::NONE);
  EXPECT_NE(error.find(".pdf"), std::string::npos) << error;
  EXPECT_EQ(classify("absent.txt", &error), InputType::NONE);
  EXPECT_NE(error.find("Cannot open"), std::string::npos) << error;
}

TEST(Meadowlark, TaggedJSON) {
  using namespace cottontail;
  std::string error;
  auto warren = meadowlark::create_meadow("tagged.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  EXPECT_FALSE(meadowlark::tag(warren, "", "null", &error));
  EXPECT_FALSE(meadowlark::tag(warren, "#", "null", &error));
  EXPECT_FALSE(meadowlark::tag(warren, "missing", "{", &error));
  ASSERT_TRUE(meadowlark::tag(warren, "note", R"({"answer":42})", &error))
      << error;
  EXPECT_FALSE(meadowlark::tag(warren, "note", "1e9999", &error));
  ASSERT_TRUE(meadowlark::tag(warren, "#note", "[false]", &error)) << error;

  warren->start();
  auto count = [&](const std::string &feature) {
    return warren->idx()->count(warren->featurizer()->featurize(feature));
  };
  EXPECT_EQ(count("#note"), 2);
  EXPECT_EQ(count("#missing"), 0);
  EXPECT_EQ(count("#"), 1);
  EXPECT_EQ(count("@"), 1);
  EXPECT_EQ(count(":"), 0);
  EXPECT_EQ(count("/"), 0);

  // Both the discovery record and the entry have ordinary JSON fields.
  for (auto query : {"(<< # @)", "(<< :example:answer: #)",
                     "(<< :answer: #note)"}) {
    auto hopper = warren->hopper_from_gcl(query, &error);
    ASSERT_NE(hopper, nullptr) << error;
    addr p, q;
    hopper->tau(minfinity + 1, &p, &q);
    EXPECT_LT(p, maxfinity) << query;
  }
  ASSERT_TRUE(meadowlark::tag(warren, "status", "null", &error)) << error;
  EXPECT_TRUE(warren->started());
  EXPECT_EQ(count("#status"), 0);
  warren->end();
  warren->start();
  EXPECT_EQ(count("#"), 2);
  EXPECT_EQ(count("#status"), 1);
  warren->end();
}

TEST(Meadowlark, WholeJSONMatchesOneJSONLRecord) {
  using namespace cottontail;
  std::string error;
  auto warren = meadowlark::create_meadow("whole-json.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  std::ofstream("record.json") << "{\n  \"answer\": [true, null]\n}\n";
  std::ofstream("record.jsonl") << "{\"answer\":[true,null]}\n";
  ASSERT_TRUE(meadowlark::append_json(warren, "record.json", &error)) << error;
  ASSERT_TRUE(meadowlark::append_jsonl(warren, "record.jsonl", &error, 1,
                                       false)) << error;
  for (const std::string &bad : std::vector<std::string>{
           "", " \n", "{", "{}\n{}", "1e9999", std::string("{}\0x", 4)}) {
    std::ofstream("record.json") << bad;
    error.clear();
    EXPECT_FALSE(meadowlark::append_json(warren, "record.json", &error));
    EXPECT_FALSE(error.empty());
  }
  warren->start();
  for (std::string query : {"/", "(>> @ (>> :type: \"json\"))", "(>> /. :)",
                            "(<< // /.)", ":", ":answer:"}) {
    std::string record;
    for (std::string path : {"./record.json", "./record.jsonl"}) {
      auto hits = warren->hopper_from_gcl("(<< " + query + " " + path + ")",
                                          &error);
      ASSERT_NE(hits, nullptr) << error;
      addr p, q;
      hits->tau(minfinity + 1, &p, &q);
      ASSERT_NE(p, maxfinity) << query << " " << path;
      if (query == ":" || query == ":answer:") {
        std::string contents;
        ASSERT_TRUE(json_convert(warren->txt()->translate(p, q), &contents,
                                 &error)) << error;
        if (path == "./record.json")
          record = contents;
        else
          EXPECT_EQ(contents, record);
      }
      hits->tau(p + 1, &p, &q);
      EXPECT_EQ(p, maxfinity) << query << " " << path;
    }
  }
  warren->end();
}

TEST(Meadowlark, JSONMetadata) {
  const std::string path = "test/books.json";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("json.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_jsonl(
      warren, path, &error, 1, false))
      << error;

  warren->start();
  std::shared_ptr<cottontail::Hopper> metadata =
      warren->idx()->hopper(warren->featurizer()->featurize("@"));
  ASSERT_NE(metadata, nullptr);
  cottontail::addr p, q;
  metadata->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  const std::string text =
      cottontail::json_translate(warren->txt()->translate(p, q));
  EXPECT_NE(text.find("\"type\": \"json\""), std::string::npos);
  EXPECT_NE(text.find("\"filename\": \"test/books.json\""),
            std::string::npos);

  std::unique_ptr<cottontail::Hopper> typed =
      warren->hopper_from_gcl("(>> @ (>> :type: \"json\"))", &error);
  ASSERT_NE(typed, nullptr) << error;
  cottontail::addr typed_p, typed_q;
  typed->tau(cottontail::minfinity + 1, &typed_p, &typed_q);
  EXPECT_EQ(typed_p, p);
  EXPECT_EQ(typed_q, q);

  std::unique_ptr<cottontail::Hopper> described = warren->hopper_from_gcl(
      "(>> (>> @ (>> :type: \"json\")) "
      "(>> :filename: \"test/books.json\"))",
      &error);
  ASSERT_NE(described, nullptr) << error;
  cottontail::addr described_p, described_q;
  described->tau(cottontail::minfinity + 1, &described_p, &described_q);
  EXPECT_EQ(described_p, p);
  EXPECT_EQ(described_q, q);

  std::unique_ptr<cottontail::Hopper> metadata_container =
      warren->hopper_from_gcl("(>> /. @)", &error);
  ASSERT_NE(metadata_container, nullptr) << error;
  cottontail::addr metadata_container_p, metadata_container_q;
  metadata_container->tau(cottontail::minfinity + 1, &metadata_container_p,
                          &metadata_container_q);
  EXPECT_EQ(metadata_container_p, cottontail::maxfinity);

  std::unique_ptr<cottontail::Hopper> data_source =
      warren->hopper_from_gcl("(<< // (>> /. :))", &error);
  ASSERT_NE(data_source, nullptr) << error;
  cottontail::addr data_name_p, data_name_q;
  data_source->tau(cottontail::minfinity + 1, &data_name_p, &data_name_q);
  ASSERT_NE(data_name_p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(
                warren->txt()->translate(data_name_p, data_name_q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");

  std::shared_ptr<cottontail::Hopper> sources =
      warren->idx()->hopper(warren->featurizer()->featurize("/"));
  ASSERT_NE(sources, nullptr);
  cottontail::addr canonical_p, canonical_q;
  sources->tau(cottontail::minfinity + 1, &canonical_p, &canonical_q);
  ASSERT_NE(canonical_p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(
                warren->txt()->translate(canonical_p, canonical_q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");
  EXPECT_NE(canonical_p, data_name_p);
  std::shared_ptr<cottontail::Hopper> file =
      warren->idx()->hopper(warren->featurizer()->featurize(path));
  ASSERT_NE(file, nullptr);
  cottontail::addr file_p, file_q;
  EXPECT_EQ(warren->idx()->count(warren->featurizer()->featurize(path)), 3);
  file->tau(canonical_p, &file_p, &file_q);
  EXPECT_EQ(file_p, canonical_p);
  EXPECT_EQ(file_q, canonical_q);
  sources->tau(canonical_p + 1, &canonical_p, &canonical_q);
  EXPECT_EQ(canonical_p, cottontail::maxfinity);
  file->tau(p, &file_p, &file_q);
  EXPECT_EQ(file_p, p);
  EXPECT_EQ(file_q, q);
  file->tau(data_name_p, &file_p, &file_q);
  EXPECT_EQ(file_p, data_name_p);

  std::shared_ptr<cottontail::Hopper> objects =
      warren->idx()->hopper(warren->featurizer()->featurize(":"));
  ASSERT_NE(objects, nullptr);
  cottontail::addr object_p, object_q;
  objects->tau(cottontail::minfinity + 1, &object_p, &object_q);
  EXPECT_NE(object_p, cottontail::maxfinity);
  EXPECT_LE(file_p, object_p);
  EXPECT_GE(file_q, object_q);

  std::unique_ptr<cottontail::Hopper> named_objects =
      warren->hopper_from_gcl("(<< : test/books.json)", &error);
  ASSERT_NE(named_objects, nullptr) << error;
  named_objects->tau(cottontail::minfinity + 1, &p, &q);
  EXPECT_EQ(p, object_p);
  EXPECT_EQ(q, object_q);
  warren->end();
}

TEST(Meadowlark, TSV) {
  const std::string path = "test/test.tsv";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("tsv.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_tsv(warren, "test/test.tsv",
                                                 &error, true, "\t", 1))
      << error;
  warren->start();
  std::unique_ptr<cottontail::Hopper> metadata =
      warren->hopper_from_gcl("(>> @ (>> :type: \"tsv\"))", &error);
  ASSERT_NE(metadata, nullptr) << error;
  cottontail::addr metadata_p, metadata_q;
  metadata->tau(cottontail::minfinity + 1, &metadata_p, &metadata_q);
  ASSERT_NE(metadata_p, cottontail::maxfinity);
  std::string description =
      cottontail::json_translate(warren->txt()->translate(metadata_p,
                                                          metadata_q));
  EXPECT_NE(description.find("\"filename\": \"test/test.tsv\""),
            std::string::npos);
  EXPECT_NE(description.find("\"separator\": \"\\t\""),
            std::string::npos);
  EXPECT_NE(description.find("\"header\": true"), std::string::npos);
  EXPECT_NE(description.find("\"header\": \"Favorite Food\""),
            std::string::npos);
  EXPECT_NE(description.find("\"feature\": \":Favorite_Food:\""),
            std::string::npos);

  std::unique_ptr<cottontail::Hopper> described = warren->hopper_from_gcl(
      "(>> (>> @ (>> :type: \"tsv\")) "
      "(>> :filename: \"test/test.tsv\"))",
      &error);
  ASSERT_NE(described, nullptr) << error;
  cottontail::addr described_p, described_q;
  described->tau(cottontail::minfinity + 1, &described_p, &described_q);
  EXPECT_EQ(described_p, metadata_p);
  EXPECT_EQ(described_q, metadata_q);

  std::unique_ptr<cottontail::Hopper> metadata_container =
      warren->hopper_from_gcl("(>> /. @)", &error);
  ASSERT_NE(metadata_container, nullptr) << error;
  cottontail::addr source_p, source_q;
  metadata_container->tau(cottontail::minfinity + 1, &source_p, &source_q);
  EXPECT_EQ(source_p, cottontail::maxfinity);

  std::unique_ptr<cottontail::Hopper> data_source =
      warren->hopper_from_gcl("(<< // (>> /. :))", &error);
  ASSERT_NE(data_source, nullptr) << error;
  data_source->tau(cottontail::minfinity + 1, &source_p, &source_q);
  ASSERT_NE(source_p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(
                warren->txt()->translate(source_p, source_q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");

  std::shared_ptr<cottontail::Hopper> file =
      warren->idx()->hopper(warren->featurizer()->featurize(path));
  ASSERT_NE(file, nullptr);
  cottontail::addr file_p, file_q;
  file->tau(metadata_p, &file_p, &file_q);
  EXPECT_EQ(file_p, metadata_p);
  EXPECT_EQ(file_q, metadata_q);
  file->tau(source_p, &file_p, &file_q);
  EXPECT_EQ(file_p, source_p);

  std::shared_ptr<cottontail::Hopper> hopper =
      warren->hopper_from_gcl(
          "(<< :Animal: (>> : (>> :Hobby: \"Mud bath\")))");
  ASSERT_NE(hopper, nullptr);
  cottontail::addr p, q;
  hopper->rho(0, &p, &q);
  std::string pig = warren->txt()->translate(p, q).substr(0, 3);
  EXPECT_EQ(pig, "Pig");
  hopper = warren->hopper_from_gcl(
      "(<< :Favorite_Food: (>> : (>> :Animal: \"Owl\")))");
  ASSERT_NE(hopper, nullptr);
  hopper->ohr(10000, &p, &q);
  std::string mouse = warren->txt()->translate(p, q).substr(0, 5);
  EXPECT_EQ(mouse, "Mouse");
  warren->end();
}

TEST(Meadowlark, TSVWithoutHeaderUsesNumericColumns) {
  const std::string path = "test/test.tsv";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("numeric-tsv.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_tsv(warren, path, &error, false,
                                                 "\t", 1))
      << error;
  warren->start();
  std::unique_ptr<cottontail::Hopper> metadata =
      warren->hopper_from_gcl("(>> @ (>> :type: \"tsv\"))", &error);
  ASSERT_NE(metadata, nullptr) << error;
  cottontail::addr metadata_p, metadata_q;
  metadata->tau(cottontail::minfinity + 1, &metadata_p, &metadata_q);
  ASSERT_NE(metadata_p, cottontail::maxfinity);
  std::string description =
      cottontail::json_translate(warren->txt()->translate(metadata_p,
                                                          metadata_q));
  EXPECT_NE(description.find("\"header\": false"), std::string::npos);
  EXPECT_NE(description.find("\"feature\": \":0:\""),
            std::string::npos);
  EXPECT_NE(description.find("\"feature\": \":1:\""),
            std::string::npos);

  std::unique_ptr<cottontail::Hopper> hopper = warren->hopper_from_gcl(
      "(<< :0: (>> : (>> :3: \"Mud bath\")))", &error);
  ASSERT_NE(hopper, nullptr) << error;
  cottontail::addr p, q;
  hopper->rho(0, &p, &q);
  EXPECT_EQ(warren->txt()->translate(p, q).substr(0, 3), "Pig");
  warren->end();
}

TEST(Meadowlark, TextFileIsOneObject) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("text.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;

  warren->start();
  std::unique_ptr<cottontail::Hopper> metadata =
      warren->hopper_from_gcl("(>> @ (>> :type: \"text\"))", &error);
  ASSERT_NE(metadata, nullptr) << error;
  cottontail::addr metadata_p, metadata_q;
  metadata->tau(cottontail::minfinity + 1, &metadata_p, &metadata_q);
  ASSERT_NE(metadata_p, cottontail::maxfinity);

  std::shared_ptr<cottontail::Hopper> objects =
      warren->idx()->hopper(warren->featurizer()->featurize(":"));
  ASSERT_NE(objects, nullptr);
  cottontail::addr object_p, object_q;
  objects->tau(cottontail::minfinity + 1, &object_p, &object_q);
  ASSERT_NE(object_p, cottontail::maxfinity);
  std::string object = warren->txt()->translate(object_p, object_q);
  EXPECT_NE(object.find("alpha beta"), std::string::npos);
  EXPECT_NE(object.find("charlie delta"), std::string::npos);
  objects->tau(object_p + 1, &object_p, &object_q);
  EXPECT_EQ(object_p, cottontail::maxfinity);

  std::unique_ptr<cottontail::Hopper> metadata_container =
      warren->hopper_from_gcl("(>> /. @)", &error);
  ASSERT_NE(metadata_container, nullptr) << error;
  cottontail::addr p, q;
  metadata_container->tau(cottontail::minfinity + 1, &p, &q);
  EXPECT_EQ(p, cottontail::maxfinity);

  std::unique_ptr<cottontail::Hopper> data_source =
      warren->hopper_from_gcl("(<< // (>> /. :))", &error);
  ASSERT_NE(data_source, nullptr) << error;
  data_source->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(warren->txt()->translate(p, q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");
  warren->end();
}

TEST(Meadowlark, CodeLinesCarryPhysicalLineNumbers) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("code.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_code(warren, path, &error))
      << error;

  warren->start();
  std::unique_ptr<cottontail::Hopper> metadata =
      warren->hopper_from_gcl("(>> @ (>> :type: \"code\"))", &error);
  ASSERT_NE(metadata, nullptr) << error;
  cottontail::addr p, q;
  metadata->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);

  std::shared_ptr<cottontail::Hopper> lines =
      warren->idx()->hopper(warren->featurizer()->featurize(":line:"));
  ASSERT_NE(lines, nullptr);
  cottontail::addr line_number;
  lines->tau(cottontail::minfinity + 1, &p, &q, &line_number);
  ASSERT_NE(p, cottontail::maxfinity);
  EXPECT_EQ(line_number, 1);
  EXPECT_NE(warren->txt()->translate(p, q).find("alpha beta"),
            std::string::npos);
  lines->tau(p + 1, &p, &q, &line_number);
  ASSERT_NE(p, cottontail::maxfinity);
  EXPECT_EQ(line_number, 3);
  EXPECT_NE(warren->txt()->translate(p, q).find("charlie delta"),
            std::string::npos);
  lines->tau(p + 1, &p, &q, &line_number);
  EXPECT_EQ(p, cottontail::maxfinity);

  std::unique_ptr<cottontail::Hopper> source =
      warren->hopper_from_gcl("(<< // (>> /. :line:))", &error);
  ASSERT_NE(source, nullptr) << error;
  source->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(warren->txt()->translate(p, q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");
  warren->end();
}

TEST(Meadowlark, TokenlessFileHasIdentityMetadataAndLocalNameOnly) {
  const std::string path = "./test/tokenless.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("tokenless.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;

  warren->start();
  auto count = [&](const std::string &feature) {
    std::shared_ptr<cottontail::Hopper> hopper =
        warren->idx()->hopper(warren->featurizer()->featurize(feature));
    size_t n = 0;
    cottontail::addr p, q;
    for (hopper->tau(cottontail::minfinity + 1, &p, &q);
         p < cottontail::maxfinity; hopper->tau(p + 1, &p, &q))
      n++;
    return n;
  };
  EXPECT_EQ(count("/"), size_t{1});
  EXPECT_EQ(count("@"), size_t{1});
  EXPECT_EQ(count("//"), size_t{1});
  EXPECT_EQ(count("/."), size_t{0});
  EXPECT_EQ(count(":"), size_t{0});
  EXPECT_EQ(count(path), size_t{3});
  auto owned = warren->idx()->hopper(warren->featurizer()->featurize(path));
  for (const std::string feature : {"/", "@", "//"}) {
    auto part = warren->idx()->hopper(warren->featurizer()->featurize(feature));
    cottontail::addr p, q, owned_p, owned_q;
    part->tau(cottontail::minfinity + 1, &p, &q);
    owned->tau(p, &owned_p, &owned_q);
    EXPECT_EQ(owned_p, p);
    EXPECT_EQ(owned_q, q);
  }

  std::shared_ptr<cottontail::Hopper> names =
      warren->idx()->hopper(warren->featurizer()->featurize("/"));
  cottontail::addr p, q;
  names->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  EXPECT_EQ(cottontail::json_translate(warren->txt()->translate(p, q))
                .substr(0, path.size() + 2),
            "\"" + path + "\"");

  bool appended = false;
  ASSERT_TRUE(cottontail::meadowlark::already_appended(
      warren, path, &appended, &error))
      << error;
  EXPECT_TRUE(appended);
  warren->end();
}

TEST(Meadowlark, TsvPathEndsAtLastToken) {
  const std::string path = "./trailing-dust.tsv";
  {
    std::ofstream input(path);
    ASSERT_TRUE(input << "alpha\t   \n   \n");
  }
  std::string error;
  auto warren =
      cottontail::meadowlark::create_meadow("tsv-dust.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(
      cottontail::meadowlark::append_tsv(warren, path, &error, false, "\t", 1))
      << error;
  const std::string dust = "test/tokenless.txt";
  ASSERT_TRUE(
      cottontail::meadowlark::append_tsv(warren, dust, &error, false, "\t", 2))
      << error;
  warren->start();
  cottontail::addr p, q, word_p, word_q;
  auto word = warren->hopper_from_gcl("alpha");
  word->tau(cottontail::minfinity + 1, &word_p, &word_q);
  ASSERT_NE(word_p, cottontail::maxfinity);
  for (const std::string feature : {":", "/."}) {
    auto part = warren->hopper_from_gcl("(<< " + feature + " " + path + ")");
    ASSERT_NE(part, nullptr);
    part->tau(cottontail::minfinity + 1, &p, &q);
    EXPECT_EQ(q, word_q);
  }
  auto name = warren->hopper_from_gcl("(<< // " + dust + ")");
  ASSERT_NE(name, nullptr);
  name->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  auto owned = warren->idx()->hopper(warren->featurizer()->featurize(dust));
  cottontail::addr owned_p, owned_q;
  owned->tau(p, &owned_p, &owned_q);
  EXPECT_EQ(owned_p, p);
  EXPECT_EQ(owned_q, q);
  warren->end();
}

TEST(Meadowlark, RestartRecognizesLegacyRawFilename) {
  const std::string path = "./legacy.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("legacy-name.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  warren->start();
  ASSERT_TRUE(warren->transaction(&error)) << error;
  cottontail::addr p, q;
  ASSERT_TRUE(warren->appender()->append(path, &p, &q, &error)) << error;
  ASSERT_TRUE(warren->annotator()->annotate(
      warren->featurizer()->featurize("/"), p, q, &error))
      << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->commit();
  warren->end();
  warren->start();

  bool appended = false;
  ASSERT_TRUE(cottontail::meadowlark::already_appended(
      warren, "legacy.txt", &appended, &error))
      << error;
  EXPECT_TRUE(appended);
  warren->end();
}

TEST(Meadowlark, AppendAllChecksFileFreshness) {
  using namespace cottontail;
  using namespace std::chrono_literals;
  std::string error;
  auto warren = meadowlark::create_meadow("freshness.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  const std::string file = "freshness.txt";
  const std::vector<meadowlark::InputFile> files = {
      {meadowlark::InputType::TEXT, file}};
  auto batch = [&] {
    return meadowlark::append_all(warren, files, &error, 1, false);
  };
  auto interval = [&](const std::string &feature) {
    warren->start();
    auto hopper =
        warren->idx()->hopper(warren->featurizer()->featurize(feature));
    addr p, q;
    hopper->tau(0, &p, &q);
    warren->end();
    return std::pair{p, q};
  };
  std::ofstream(file) << "first";
  auto initial = std::filesystem::last_write_time(file);
  ASSERT_TRUE(batch()) << error;
  auto original = interval("/");
  ASSERT_NE(original.first, maxfinity);
  EXPECT_EQ(interval("/#mtime"), original);
  EXPECT_EQ(interval("/#size"), original);
  warren->start();
  auto stored =
      meadowlark::FileFreshness(warren).at(original.first, original.second);
  ASSERT_TRUE(stored && stored->mtime && stored->size);
  auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::file_clock::to_sys(initial).time_since_epoch())
                .count();
  EXPECT_EQ(*stored->mtime, ns);
  EXPECT_EQ(*stored->size, 5);
  auto metadata = warren->hopper_from_gcl("@", &error);
  ASSERT_NE(metadata, nullptr) << error;
  addr p, q;
  metadata->tau(0, &p, &q);
  ASSERT_LT(p, maxfinity);
  auto text = json_translate(warren->txt()->translate(p, q));
  EXPECT_NE(text.find("\"mtime\": \"" + std::to_string(ns) + "\""),
            std::string::npos);
  EXPECT_NE(text.find("\"size\": 5"), std::string::npos);
  warren->end();
  ASSERT_TRUE(batch()) << error;
  EXPECT_EQ(interval("/"), original);

  std::ofstream(file) << "other";
  std::filesystem::last_write_time(file, initial - 1h);
  ASSERT_TRUE(batch()) << error;
  EXPECT_EQ(interval("/"), original);
  std::filesystem::last_write_time(file, initial + 1h);
  ASSERT_TRUE(batch()) << error;
  auto newer = interval("/");
  EXPECT_GT(newer.first, original.second);
  std::ofstream(file) << "different size";
  std::filesystem::last_write_time(file, initial);
  ASSERT_TRUE(batch()) << error;
  EXPECT_GT(interval("/").first, newer.second);

  // Supplied bytes can have the same name as a real file. Each recorded
  // attribute must also work on its own in an otherwise unstamped meadow.
  for (const std::string feature : {"/#mtime", "/#size"}) {
    ASSERT_TRUE(meadowlark::append_text(warren, file, "supplied", &error))
        << error;
    auto legacy = interval("/");
    EXPECT_EQ(interval("/#size").first, maxfinity);
    EXPECT_EQ(interval("/#mtime").first, maxfinity);
    ASSERT_TRUE(batch()) << error;
    EXPECT_EQ(interval("/"), legacy);
    ASSERT_TRUE(warren->transaction(&error)) << error;
    ASSERT_TRUE(warren->annotator()->annotate(
        warren->featurizer()->featurize(feature), legacy.first, legacy.second,
        addr{0}, &error))
        << error;
    ASSERT_TRUE(warren->ready(&error)) << error;
    warren->commit();
    ASSERT_TRUE(batch()) << error;
    EXPECT_GT(interval("/").first, legacy.second);
  }
}

TEST(Meadowlark, AppendPlanMixesFileTypes) {
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("append-plan.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  std::ofstream("array.json") << "[1,\n2,\n3]";
  std::ofstream("scalar.json") << "false";
  std::vector<cottontail::meadowlark::InputFile> files = {
      {cottontail::meadowlark::InputType::TEXT, "test/sonnet0.txt"},
      {cottontail::meadowlark::InputType::JSONL, "test/books.json"},
      {cottontail::meadowlark::InputType::CODE, "test/code.txt"},
      {cottontail::meadowlark::InputType::JSON, "array.json"},
      {cottontail::meadowlark::InputType::JSON, "scalar.json"},
      {cottontail::meadowlark::InputType::TSV, "test/test.tsv"},
      {cottontail::meadowlark::InputType::TEXT, "test/sonnet1.txt"},
  };
  size_t unique_files = files.size();
  files.push_back(files.front());
  ASSERT_TRUE(
      cottontail::meadowlark::append_all(warren, files, &error, 2, false))
      << error;
  ASSERT_TRUE(
      cottontail::meadowlark::append_all(warren, files, &error, 2, false))
      << error;

  warren->start();
  std::shared_ptr<cottontail::Hopper> sources =
      warren->idx()->hopper(warren->featurizer()->featurize("/"));
  ASSERT_NE(sources, nullptr);
  cottontail::addr p, q;
  for (const std::string feature : {"/#mtime", "/#size", ":mtime:", ":size:"}) {
    auto metadata =
        warren->idx()->hopper(warren->featurizer()->featurize(feature));
    size_t entries = 0;
    for (metadata->tau(0, &p, &q); p != cottontail::maxfinity;
         metadata->tau(p + 1, &p, &q))
      ++entries;
    EXPECT_EQ(entries, unique_files) << feature;
  }
  size_t count = 0;
  for (sources->tau(cottontail::minfinity + 1, &p, &q);
       p < cottontail::maxfinity; sources->tau(p + 1, &p, &q))
    count++;
  EXPECT_EQ(count, unique_files);
  for (std::string path : {"./array.json", "./scalar.json"}) {
    auto objects = warren->hopper_from_gcl("(<< : " + path + ")", &error);
    ASSERT_NE(objects, nullptr) << error;
    objects->tau(cottontail::minfinity + 1, &p, &q);
    ASSERT_NE(p, cottontail::maxfinity) << path;
    objects->tau(p + 1, &p, &q);
    EXPECT_EQ(p, cottontail::maxfinity) << path;
  }
  for (const std::string &type :
       std::vector<std::string>{"text", "json", "code", "tsv"}) {
    std::unique_ptr<cottontail::Hopper> metadata = warren->hopper_from_gcl(
        "(>> @ (>> :type: \"" + type + "\"))", &error);
    ASSERT_NE(metadata, nullptr) << error;
    metadata->tau(cottontail::minfinity + 1, &p, &q);
    EXPECT_NE(p, cottontail::maxfinity) << type;
  }
  warren->end();
}

TEST(Meadowlark, FileOrientedTfIdfForage) {
  const std::string path = "test/code.txt";
  const std::string tag = "file-oriented";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;
  std::map<std::string, std::string> reserved = {{"filename", path}};
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", "reserved", reserved, &error, 1));
  std::map<std::string, std::string> historical = {{"contents", ":"}};
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", "historical", historical, &error, 1));
  std::map<std::string, std::string> parameters = {
      {"container", "/."}, {"stemmer", "porter"}};
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", tag, parameters, &error, 1))
      << error;
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", tag, &error, 1))
      << error;

  warren->start();
  bool foraged = false;
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(
      warren, path, "tf-idf", tag, &foraged, &error))
      << error;
  EXPECT_TRUE(foraged);
  EXPECT_NE(cottontail::meadowlark::TfIdfForager::make(warren, tag, &error),
            nullptr)
      << error;
  EXPECT_NE(cottontail::meadowlark::TfIdfStats::make(tag, warren, &error),
            nullptr)
      << error;

  std::unique_ptr<cottontail::Hopper> primary = warren->hopper_from_gcl(
      "(>> (>> (>> (>> @ (>> :type: \"forager\")) "
      "(>> :name: \"tf-idf\")) (>> :tag: \"file-oriented\")) :query:)",
      &error);
  ASSERT_NE(primary, nullptr) << error;
  cottontail::addr p, q;
  primary->tau(cottontail::minfinity + 1, &p, &q);
  ASSERT_NE(p, cottontail::maxfinity);
  cottontail::meadowlark::ForagerMetadata metadata;
  ASSERT_TRUE(cottontail::meadowlark::json2forager(
      warren->txt()->translate(p, q), &metadata, &error))
      << error;
  EXPECT_TRUE(metadata.has_query);
  EXPECT_FALSE(metadata.has_filename);
  EXPECT_EQ(metadata.query, ":");
  warren->end();
}

TEST(Meadowlark, EraseFileByPath) {
  const std::string path = "test/code.txt";
  const std::string other = "test/sonnet0.txt";
  std::string error;
  auto warren =
      cottontail::meadowlark::create_meadow("erase-file.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_code(warren, path, &error))
      << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, other, &error))
      << error;
  std::map<std::string, std::string> parameters = {{"container", "/."},
                                                   {"stemmer", "null"}};
  ASSERT_TRUE(cottontail::meadowlark::forage_all(
      warren, {path, other}, ":", "tf-idf", "both", parameters, &error, 2))
      << error;

  auto expect_hits = [&](const std::string &query, size_t expected) {
    SCOPED_TRACE(query);
    auto hopper = warren->hopper_from_gcl(query, &error);
    ASSERT_NE(hopper, nullptr) << error;
    cottontail::addr p, q;
    size_t n = 0;
    for (hopper->tau(cottontail::minfinity + 1, &p, &q);
         p < cottontail::maxfinity; hopper->tau(p + 1, &p, &q))
      n++;
    EXPECT_EQ(n, expected);
  };

  warren->start();
  expect_hits("(<< : " + path + ")", 1);
  expect_hits("(<< @ " + path + ")", 2);
  expect_hits("tf-idf:both:tf:alpha", 1);
  expect_hits("tf-idf:both:total:items", 2);
  warren->end();
  ASSERT_TRUE(cottontail::meadowlark::erase(warren, path, &error)) << error;
  ASSERT_TRUE(cottontail::meadowlark::erase(warren, path, &error)) << error;

  warren->start();
  expect_hits(path, 0);
  expect_hits(":line:", 0);
  expect_hits("tf-idf:both:tf:alpha", 0);
  expect_hits("tf-idf:both:total:items", 1);
  for (const std::string feature : {"/", "//", "/.", ":"}) {
    expect_hits(feature, 1);
    expect_hits("(<< " + feature + " " + other + ")", 1);
  }
  expect_hits("@", 3);
  expect_hits("(<< @ " + other + ")", 2);
  expect_hits("(>> @ :query:)", 1);
  bool found;
  ASSERT_TRUE(
      cottontail::meadowlark::already_appended(warren, path, &found, &error));
  EXPECT_FALSE(found);
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(warren, path, "tf-idf",
                                                      "both", &found, &error));
  EXPECT_FALSE(found);
  warren->end();

  ASSERT_TRUE(cottontail::meadowlark::append_code(warren, path, &error))
      << error;
  ASSERT_TRUE(cottontail::meadowlark::forage(warren, path, ":", "tf-idf",
                                             "both", &error, 1))
      << error;
  warren->start();
  expect_hits("(<< : " + path + ")", 1);
  expect_hits("(<< @ " + path + ")", 2);
  expect_hits("tf-idf:both:tf:alpha", 1);
  warren->end();
}

TEST(Meadowlark, FailedReplacementPreservesFile) {
  using namespace cottontail;
  const std::string filename = "replacement.jsonl";
  std::string error;
  auto warren = meadowlark::create_meadow("replacement.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(meadowlark::append_text(warren, filename, "original", &error))
      << error;
  std::ofstream(filename) << "{\"a\":1}\n{\n";
  EXPECT_FALSE(meadowlark::append_jsonl(warren, filename, &error, 1, false));

  auto expect_file = [&](const std::string &text) {
    warren->start();
    auto objects = warren->hopper_from_gcl("(<< : ./replacement.jsonl)", &error);
    ASSERT_NE(objects, nullptr) << error;
    addr p, q;
    objects->tau(minfinity + 1, &p, &q);
    ASSERT_NE(p, maxfinity);
    EXPECT_TRUE(warren->txt()->translate(p, q).starts_with(text));
    objects->tau(p + 1, &p, &q);
    EXPECT_EQ(p, maxfinity);
    warren->end();
  };
  ASSERT_NO_FATAL_FAILURE(expect_file("original"));
  std::ofstream(filename) << "changed\n";
  ASSERT_TRUE(meadowlark::append_text(warren, filename, &error)) << error;
  ASSERT_NO_FATAL_FAILURE(expect_file("changed"));
}

TEST(Meadowlark, DamagedGzipPreservesFile) {
  using namespace cottontail;
  const std::string filename = "replacement.txt.gz";
  auto write_gzip = [&](const char *text) {
    gzFile output = gzopen(filename.c_str(), "wb");
    ASSERT_NE(output, nullptr);
    EXPECT_GT(gzputs(output, text), 0);
    ASSERT_EQ(gzclose(output), Z_OK);
  };
  std::string error;
  auto warren = meadowlark::create_meadow("gzip-replacement.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_NO_FATAL_FAILURE(write_gzip("original\n"));
  ASSERT_TRUE(meadowlark::append_text(warren, filename, &error)) << error;

  // Keep the compressed payload but remove its trailer. zcat can return the
  // replacement line before reporting that the member is incomplete.
  ASSERT_NO_FATAL_FAILURE(write_gzip("replacement\n"));
  std::filesystem::resize_file(filename, std::filesystem::file_size(filename) - 8);
  EXPECT_FALSE(meadowlark::append_text(warren, filename, &error));
  EXPECT_FALSE(meadowlark::append_code(warren, filename, &error));
  warren->start();
  auto objects = warren->hopper_from_gcl("(<< : ./replacement.txt.gz)", &error);
  ASSERT_NE(objects, nullptr) << error;
  addr p, q;
  objects->tau(minfinity + 1, &p, &q);
  ASSERT_NE(p, maxfinity);
  EXPECT_TRUE(warren->txt()->translate(p, q).starts_with("original"));
  objects->tau(p + 1, &p, &q);
  EXPECT_EQ(p, maxfinity);
  warren->end();
}

TEST(Meadowlark, ForageAllUsesMeadowSelectors) {
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("forage-all.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  std::vector<cottontail::meadowlark::InputFile> files = {
      {cottontail::meadowlark::InputType::TEXT, "test/sonnet0.txt"},
      {cottontail::meadowlark::InputType::TEXT, "test/sonnet1.txt"},
  };
  ASSERT_TRUE(
      cottontail::meadowlark::append_all(warren, files, &error, 2, false))
      << error;
  std::map<std::string, std::string> no_parameters;
  ASSERT_TRUE(cottontail::meadowlark::forage_all(
      warren, {"test/sonnet*.txt"}, ":", "null", "pattern", no_parameters,
      &error, 2))
      << error;

  warren->start();
  for (const auto &file : files) {
    bool foraged = false;
    ASSERT_TRUE(cottontail::meadowlark::already_foraged(
        warren, file.filename, "null", "pattern", &foraged, &error))
        << error;
    EXPECT_TRUE(foraged) << file.filename;
  }
  warren->end();

  EXPECT_FALSE(cottontail::meadowlark::forage_all(
      warren, {"missing*.txt"}, ":", "null", "pattern", &error, 2));
  ASSERT_TRUE(cottontail::meadowlark::forage_all(
      warren, {}, ":", "null", "all", no_parameters, &error, 2))
      << error;
}

TEST(Meadowlark, ExplicitZeroResultForageWritesCompletion) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("zero-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;
  std::map<std::string, std::string> no_parameters;
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":not-present:", "null", "zero", no_parameters, &error,
      1))
      << error;
  warren->start();
  bool foraged = false;
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(
      warren, path, "null", "zero", &foraged, &error))
      << error;
  EXPECT_TRUE(foraged);
  warren->end();
}

TEST(Meadowlark, RefusesLegacyForagerDefinition) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("legacy-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;
  warren->start();
  ASSERT_TRUE(warren->transaction(&error)) << error;
  cottontail::addr p, q;
  ASSERT_TRUE(cottontail::json_append(
      "{\"type\":\"forager\",\"name\":\"tf-idf\","
      "\"tag\":\"old\",\"parameters\":{\"contents\":\":\","
      "\"start\":\"0\",\"end\":\"1\"}}",
      warren, &p, &q, "@", &error))
      << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->commit();
  warren->end();

  std::map<std::string, std::string> parameters = {{"container", ":"}};
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", "old", parameters, &error, 1));
  EXPECT_NE(error.find("historical interval metadata"), std::string::npos);
}

TEST(Meadowlark, ForagerDefinitionIsImmutable) {
  const std::string path = "test/code.txt";
  const std::string tag = "immutable";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("immutable-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;

  std::map<std::string, std::string> parameters = {
      {"container", "/."}, {"stemmer", "porter"}};
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", tag, parameters, &error, 1))
      << error;

  std::map<std::string, std::string> changed = {
      {"container", ":"}, {"stemmer", "porter"}};
  error.clear();
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", tag, changed, &error, 1));
  EXPECT_NE(error.find("specification does not match"), std::string::npos);

  error.clear();
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, "#", "tf-idf", tag, &error, 1));
  EXPECT_NE(error.find("query does not match"), std::string::npos);

  error.clear();
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", tag, &error, 1))
      << error;

  warren->start();
  EXPECT_NE(cottontail::meadowlark::TfIdfForager::make(warren, tag, &error),
            nullptr)
      << error;
  error.clear();
  EXPECT_EQ(cottontail::meadowlark::TfIdfForager::make(warren, "missing",
                                                       &error),
            nullptr);
  EXPECT_NE(error.find("No current forager definition"), std::string::npos);
  warren->end();
}

TEST(Meadowlark, InvalidForagerSpecificationDoesNotPublishDefinition) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("invalid-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;

  std::map<std::string, std::string> parameters = {
      {"container", "/."}, {"stemmer", "porter"}};
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, "(", "tf-idf", "bad-query", parameters, &error, 1));

  std::map<std::string, std::string> bad_stemmer = {
      {"container", "/."}, {"stemmer", "not-a-stemmer"}};
  error.clear();
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", "bad-stemmer", bad_stemmer, &error, 1));

  warren->start();
  for (const std::string tag : {"bad-query", "bad-stemmer"}) {
    std::unique_ptr<cottontail::Hopper> definition = warren->hopper_from_gcl(
        "(>> (>> (>> (>> @ (>> :type: \"forager\")) "
        "(>> :name: \"tf-idf\")) (>> :tag: \"" +
            tag + "\")) :query:)",
        &error);
    ASSERT_NE(definition, nullptr) << error;
    cottontail::addr p, q;
    definition->tau(cottontail::minfinity + 1, &p, &q);
    EXPECT_EQ(p, cottontail::maxfinity) << tag;
  }
  warren->end();
}

TEST(Meadowlark, DefaultForagerTagUsesPrimaryDefinition) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("default-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;
  std::map<std::string, std::string> parameters = {
      {"container", "/."}, {"stemmer", "porter"}};
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, path, ":", "", "", parameters, &error, 1))
      << error;

  warren->start();
  bool foraged = false;
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(
      warren, path, "", "", &foraged, &error))
      << error;
  EXPECT_TRUE(foraged);
  EXPECT_NE(cottontail::meadowlark::TfIdfForager::make(warren, "", &error),
            nullptr)
      << error;

  std::shared_ptr<cottontail::Stats> stats =
      cottontail::meadowlark::TfIdfStats::make("", warren, &error);
  ASSERT_NE(stats, nullptr) << error;
  EXPECT_EQ(stats->recipe(), "none");
  std::unique_ptr<cottontail::Hopper> actual = stats->container_hopper();
  std::unique_ptr<cottontail::Hopper> expected =
      warren->hopper_from_gcl("/.", &error);
  ASSERT_NE(actual, nullptr);
  ASSERT_NE(expected, nullptr) << error;
  cottontail::addr actual_p, actual_q, expected_p, expected_q;
  actual->tau(cottontail::minfinity + 1, &actual_p, &actual_q);
  expected->tau(cottontail::minfinity + 1, &expected_p, &expected_q);
  EXPECT_EQ(actual_p, expected_p);
  EXPECT_EQ(actual_q, expected_q);
  warren->end();
}

TEST(Meadowlark, TfIdfForageIsScopedToSelectedTsvFile) {
  const std::string tsv = "test/test.tsv";
  const std::string other = "test/sonnet0.txt";
  const std::string tag = "table-scope";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("scoped-forage.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_tsv(warren, tsv, &error, false,
                                                 "\t", 3))
      << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, other, &error))
      << error;

  std::map<std::string, std::string> parameters = {
      {"container", ":"}, {"id", ":0:"}, {"stemmer", "porter"}};
  ASSERT_TRUE(cottontail::meadowlark::forage(
      warren, tsv, ":1:", "tf-idf", tag, parameters, &error, 3))
      << error;

  warren->start();
  bool foraged = false;
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(
      warren, tsv, "tf-idf", tag, &foraged, &error))
      << error;
  EXPECT_TRUE(foraged);
  ASSERT_TRUE(cottontail::meadowlark::already_foraged(
      warren, other, "tf-idf", tag, &foraged, &error))
      << error;
  EXPECT_FALSE(foraged);

  std::unique_ptr<cottontail::Hopper> contents =
      warren->hopper_from_gcl("(<< :1: test/test.tsv)", &error);
  ASSERT_NE(contents, nullptr) << error;
  cottontail::addr p, q;
  cottontail::addr expected_items = 0;
  for (contents->tau(cottontail::minfinity + 1, &p, &q);
       p < cottontail::maxfinity; contents->tau(p + 1, &p, &q))
    expected_items++;
  ASSERT_GT(expected_items, 0);

  std::shared_ptr<cottontail::Featurizer> total =
      cottontail::TaggingFeaturizer::make(
          warren->featurizer(), "tf-idf:table-scope:total", &error);
  ASSERT_NE(total, nullptr) << error;
  std::unique_ptr<cottontail::Hopper> totals =
      warren->idx()->hopper(total->featurize("items"));
  ASSERT_NE(totals, nullptr);
  std::unique_ptr<cottontail::Hopper> file =
      warren->idx()->hopper(warren->featurizer()->featurize(tsv));
  ASSERT_NE(file, nullptr);
  cottontail::addr actual_items = 0;
  cottontail::addr n;
  for (totals->tau(cottontail::minfinity + 1, &p, &q, &n);
       p < cottontail::maxfinity; totals->tau(p + 1, &p, &q, &n)) {
    actual_items += n;
    cottontail::addr file_p, file_q;
    file->rho(p, &file_p, &file_q);
    EXPECT_LE(file_p, p);
    EXPECT_GE(file_q, q);
  }
  EXPECT_EQ(actual_items, expected_items);

  std::shared_ptr<cottontail::Featurizer> tf =
      cottontail::TaggingFeaturizer::make(
          warren->featurizer(), "tf-idf:table-scope:tf", &error);
  ASSERT_NE(tf, nullptr) << error;
  std::shared_ptr<cottontail::Stemmer> stemmer =
      cottontail::Stemmer::make("porter", "", &error);
  ASSERT_NE(stemmer, nullptr) << error;
  EXPECT_GT(warren->idx()->count(tf->featurize(stemmer->stem("brown"))), 0);
  EXPECT_EQ(warren->idx()->count(tf->featurize(stemmer->stem("love"))), 0);
  warren->end();
}

TEST(Meadowlark, LegacyTfIdfRemainsReadableButCannotBeExtended) {
  const std::string path = "test/code.txt";
  std::string error;
  std::shared_ptr<cottontail::Warren> warren =
      cottontail::meadowlark::create_meadow("legacy-stats.meadow", &error);
  ASSERT_NE(warren, nullptr) << error;
  ASSERT_TRUE(cottontail::meadowlark::append_text(warren, path, &error))
      << error;

  warren->start();
  ASSERT_TRUE(warren->transaction(&error)) << error;
  const std::string metadata =
      "{\"name\":\"tf-idf\",\"tag\":\"\",\"parameters\":{"
      "\"container\":\":\",\"gcl\":\":\",\"stemmer\":\"porter\"}}";
  cottontail::addr p, q;
  ASSERT_TRUE(warren->appender()->append(metadata, &p, &q, &error)) << error;
  ASSERT_TRUE(warren->annotator()->annotate(
      warren->featurizer()->featurize("@"), p, q, &error))
      << error;
  ASSERT_TRUE(warren->annotator()->annotate(
      warren->featurizer()->featurize("@tf-idf:"), p, q, &error))
      << error;
  std::shared_ptr<cottontail::Featurizer> total =
      cottontail::TaggingFeaturizer::make(warren->featurizer(),
                                          "tf-idf:total", &error);
  ASSERT_NE(total, nullptr) << error;
  ASSERT_TRUE(warren->annotator()->annotate(total->featurize("items"), p, p,
                                            cottontail::addr{1}, &error))
      << error;
  ASSERT_TRUE(warren->annotator()->annotate(total->featurize("length"), p, p,
                                            cottontail::addr{4}, &error))
      << error;
  ASSERT_TRUE(warren->ready(&error)) << error;
  warren->commit();
  warren->end();

  warren->start();
  std::shared_ptr<cottontail::Stats> stats =
      cottontail::meadowlark::TfIdfStats::make("", warren, &error);
  ASSERT_NE(stats, nullptr) << error;
  EXPECT_EQ(stats->recipe(), "");
  EXPECT_DOUBLE_EQ(stats->avgl(), 4.0);
  warren->end();

  std::map<std::string, std::string> parameters = {
      {"container", ":"}, {"stemmer", "porter"}};
  error.clear();
  EXPECT_FALSE(cottontail::meadowlark::forage(
      warren, path, ":", "tf-idf", "", parameters, &error, 1));
  EXPECT_NE(error.find("remains readable but cannot be extended"),
            std::string::npos);
}
