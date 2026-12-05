#ifndef COTTONTAIL_MEADOWLARK_MEADOWLARK_H_
#define COTTONTAIL_MEADOWLARK_MEADOWLARK_H_

#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "src/warren.h"

namespace cottontail {
namespace meadowlark {

extern const std::string DEFAULT_MEADOW;

enum class InputType { NONE, TSV, JSONL, TEXT, CODE, JSON };

// Classify a regular file for managed ingestion. On NONE, report why in error.
InputType classify(const std::string &filename, std::string *error = nullptr);

struct InputFile {
  InputType type = InputType::NONE;
  std::string filename;
};

bool is_meadow(std::shared_ptr<Warren> warren, std::string *error = nullptr);
std::shared_ptr<Warren> create_meadow(const std::string &meadow,
                                      const std::string &recipe,
                                      std::string *error = nullptr,
                                      bool recreate = false);
std::shared_ptr<Warren> create_meadow(const std::string &meadow,
                                      std::string *error = nullptr);
std::shared_ptr<Warren> create_meadow(std::string *error = nullptr);
std::shared_ptr<Warren> open_meadow(const std::string &meadow,
                                    std::string *error = nullptr);
std::shared_ptr<Warren> open_meadow(std::string *error = nullptr);
// Read the filename inventory from a started Warren.
bool meadow_inventory(std::shared_ptr<Warren> warren,
                      std::vector<std::string> *paths, std::string *error = nullptr);
bool already_appended(std::shared_ptr<Warren> warren,
                      const std::string &filename, bool *appended,
                      std::string *error = nullptr);
bool erase(std::shared_ptr<Warren> warren, const std::string &filename,
           std::string *error = nullptr);
// Append one JSON value under #tag. A first use also publishes its example at #.
bool tag(std::shared_ptr<Warren> warren, const std::string &tag,
         const std::string &json, std::string *error = nullptr);
bool append_tsv(std::shared_ptr<Warren> warren, const std::string &filename,
                std::string *error = nullptr, bool header = false,
                std::string separator = "\t", size_t threads = 0);
bool append_jsonl(std::shared_ptr<Warren> warren, const std::string &filename,
                  std::string *error = nullptr, size_t threads = 0,
                  bool verbose = true);
bool append_json(std::shared_ptr<Warren> warren, const std::string &filename,
                 std::string *error = nullptr);
bool append_text(std::shared_ptr<Warren> warren, const std::string &filename,
                 std::string *error = nullptr);
// Store supplied text under the given Meadowlark filename.
bool append_text(std::shared_ptr<Warren> warren, const std::string &filename,
                 const std::string &contents, std::string *error = nullptr);
bool append_code(std::shared_ptr<Warren> warren, const std::string &filename,
                 std::string *error = nullptr);
bool append_all(std::shared_ptr<Warren> warren,
                const std::vector<InputFile> &files,
                std::string *error = nullptr, size_t threads = 0,
                bool verbose = true);
bool already_foraged(std::shared_ptr<Warren> warren,
                     const std::string &filename, const std::string &name,
                     const std::string &tag, bool *foraged,
                     std::string *error = nullptr);
bool forage(std::shared_ptr<Warren> warren,
            const std::string &filename, const std::string &query,
            const std::string &name, const std::string &tag,
            const std::map<std::string, std::string> &parameters,
            std::string *error = nullptr, size_t threads = 0);
bool forage(std::shared_ptr<Warren> warren,
            const std::string &filename, const std::string &query,
            const std::string &name, const std::string &tag,
            std::string *error = nullptr, size_t threads = 0);
bool forage_all(std::shared_ptr<Warren> warren,
                const std::vector<std::string> &filenames,
                const std::string &query, const std::string &name,
                const std::string &tag,
            const std::map<std::string, std::string> &parameters,
            std::string *error = nullptr, size_t threads = 0);
bool forage_all(std::shared_ptr<Warren> warren,
                const std::vector<std::string> &filenames,
                const std::string &query, const std::string &name,
                const std::string &tag, std::string *error = nullptr,
                size_t threads = 0);
} // namespace meadowlark
} // namespace cottontail

#endif // COTTONTAIL_MEADOWLARK_MEADOWLARK_H_
