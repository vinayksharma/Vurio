// SPEC-2 (spec/api/v1): the published specification of the API, every
// service. src/api/dedup.proto is the definition; these tests keep what
// is published in step with it:
//   - every service, call, message, field, enum and enum value is
//     described;
//   - a field that carries JSON or a CEL expression says which schema or
//     environment of the pipeline specification it follows;
//   - spec/api/v1/reference.md is what the definition generates;
//   - spec/api/v1/api.lock.json records the shape clients rely on, and a
//     change that would break a client is refused;
//   - what the server writes conforms to the schemas the API points at.
// VURIO_UPDATE_SPEC=1 rewrites the generated files. A breaking change
// also needs VURIO_ALLOW_BREAKING=1.

#include "adjustments/adjustment_document.hpp"
#include "adjustments/condition.hpp"
#include "adjustments/pipeline_graph.hpp"
#include "adjustments/pipeline_schema.hpp"
#include "adjustments/recipe_store.hpp"
#include "adjustments/tool_registry.hpp"
#include "mini_json_schema.hpp"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <google/protobuf/compiler/importer.h>
#include <google/protobuf/descriptor.h>
#include <gtest/gtest.h>
#include <map>
#include <nlohmann/json.hpp>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace MediaDedup::Adjustments;
using ojson = nlohmann::ordered_json;
namespace gpb = google::protobuf;

namespace
{
    // Every service of the definition, in its order.
    const std::vector<std::string> kServices = {"SecurityService",    "ConfigService",           "MediaLocationsService",
                                                "DuplicatesService",  "AdvancedSettingsService", "MediaService",
                                                "AdjustmentsService", "RecipesService",          "PreviewService",
                                                "CatalogueService"};
    const char *kPipelineSchemaLink = "../../pipeline/v1/pipeline.schema.json";
    const char *kEnvironmentLink = "../../pipeline/v1/environment.yaml";

    struct Errors : gpb::compiler::MultiFileErrorCollector
    {
        std::string text;
        void RecordError(absl::string_view filename, int line, int column, absl::string_view message) override
        {
            text += std::string(filename) + ":" + std::to_string(line + 1) + ":" + std::to_string(column + 1) + ": " +
                    std::string(message) + "\n";
        }
    };

    // The definition, read from its source so that comments are kept.
    struct Definition
    {
        gpb::compiler::DiskSourceTree tree;
        Errors errors;
        std::unique_ptr<gpb::compiler::Importer> importer;
        const gpb::FileDescriptor *file = nullptr;

        Definition()
        {
            tree.MapPath("", VURIO_API_PROTO_DIR);
            importer = std::make_unique<gpb::compiler::Importer>(&tree, &errors);
            file = importer->Import("dedup.proto");
        }
    };

    Definition &definition()
    {
        static Definition d;
        return d;
    }

    std::string str(absl::string_view s) { return std::string(s); }

    // A description: the comment's text, and the tags that link it to the
    // pipeline specification.
    struct Doc
    {
        std::string text;                   // without the tag lines
        std::vector<std::string> json_refs; // "@json <ref>", in order
        bool json_none = false;             // "@json none": JSON with no published schema
        bool plain_text = false;            // "@text": named *_json, but plain text
        std::string cel;                    // "@cel <environment>"
    };

    template <typename D>
    Doc docOf(const D *descriptor)
    {
        Doc doc;
        gpb::SourceLocation location;
        if (!descriptor->GetSourceLocation(&location))
            return doc;
        std::istringstream lines(location.leading_comments + location.trailing_comments);
        std::string line;
        std::vector<std::string> kept;
        while (std::getline(lines, line))
        {
            if (!line.empty() && line[0] == ' ')
                line.erase(0, 1);
            while (!line.empty() && (line.back() == ' ' || line.back() == '\r'))
                line.pop_back();
            if (line.rfind("@json ", 0) == 0)
            {
                const std::string ref = line.substr(6);
                if (ref == "none")
                    doc.json_none = true;
                else
                    doc.json_refs.push_back(ref);
            }
            else if (line.rfind("@cel ", 0) == 0)
                doc.cel = line.substr(5);
            else if (line == "@text")
                doc.plain_text = true;
            else
                kept.push_back(line);
        }
        while (!kept.empty() && kept.back().empty())
            kept.pop_back();
        for (size_t i = 0; i < kept.size(); ++i)
            doc.text += (i ? "\n" : "") + kept[i];
        return doc;
    }

    // "DuplicateGroupUpdate.UpdateType" for an enum declared in a message.
    std::string enumName(const gpb::EnumDescriptor *e)
    {
        return (e->containing_type() ? str(e->containing_type()->name()) + "." : std::string()) + str(e->name());
    }

    std::string typeName(const gpb::FieldDescriptor *field)
    {
        if (field->is_map())
            return "map<" + typeName(field->message_type()->map_key()) + ", " +
                   typeName(field->message_type()->map_value()) + ">";
        if (field->message_type())
            return str(field->message_type()->name());
        if (field->enum_type())
            return enumName(field->enum_type());
        return str(field->type_name());
    }

    bool repeated(const gpb::FieldDescriptor *field) { return field->is_repeated() && !field->is_map(); }

    std::vector<const gpb::ServiceDescriptor *> services()
    {
        std::vector<const gpb::ServiceDescriptor *> out;
        const gpb::FileDescriptor *file = definition().file;
        for (int i = 0; file && i < file->service_count(); ++i)
            for (const auto &name : kServices)
                if (str(file->service(i)->name()) == name)
                    out.push_back(file->service(i));
        return out;
    }

    void reach(const gpb::Descriptor *message, std::set<const gpb::Descriptor *> &seen)
    {
        if (!message || message->options().map_entry() || !seen.insert(message).second)
            return;
        for (int i = 0; i < message->field_count(); ++i)
        {
            const gpb::FieldDescriptor *field = message->field(i);
            if (field->is_map())
                reach(field->message_type()->map_value()->message_type(), seen);
            else
                reach(field->message_type(), seen);
        }
    }

    // The messages the covered services use, in the definition's order.
    std::vector<const gpb::Descriptor *> messages()
    {
        std::set<const gpb::Descriptor *> seen;
        for (const auto *service : services())
            for (int i = 0; i < service->method_count(); ++i)
            {
                reach(service->method(i)->input_type(), seen);
                reach(service->method(i)->output_type(), seen);
            }
        std::vector<const gpb::Descriptor *> out;
        const gpb::FileDescriptor *file = definition().file;
        for (int i = 0; file && i < file->message_type_count(); ++i)
            if (seen.count(file->message_type(i)))
                out.push_back(file->message_type(i));
        return out;
    }

    // The enums the covered messages use, in the order met.
    std::vector<const gpb::EnumDescriptor *> enums()
    {
        std::vector<const gpb::EnumDescriptor *> out;
        for (const auto *message : messages())
            for (int i = 0; i < message->field_count(); ++i)
                if (const gpb::EnumDescriptor *e = message->field(i)->enum_type())
                    if (std::find(out.begin(), out.end(), e) == out.end())
                        out.push_back(e);
        return out;
    }

    bool carriesJson(const gpb::FieldDescriptor *field)
    {
        const std::string name = str(field->name());
        return field->type() == gpb::FieldDescriptor::TYPE_STRING &&
               (name == "json" || (name.size() > 5 && name.compare(name.size() - 5, 5, "_json") == 0));
    }

    // "urn:vurio:pipeline:v1#/$defs/chain" → the definition's name ("" for
    // the whole schema); false when it does not name the pipeline schema.
    bool schemaRef(const std::string &ref, const ojson &schema, std::string &def)
    {
        const std::string id = schema.value("$id", std::string());
        if (ref == id)
        {
            def.clear();
            return true;
        }
        const std::string prefix = id + "#/$defs/";
        if (ref.rfind(prefix, 0) != 0)
            return false;
        def = ref.substr(prefix.size());
        return schema["$defs"].contains(def);
    }

    // --- the reference page -------------------------------------------------

    std::string cell(std::string text)
    {
        std::string out;
        for (char c : text)
        {
            if (c == '\n')
                out += ' ';
            else if (c == '|')
                out += "\\|";
            else
                out += c;
        }
        return out;
    }

    std::string anchor(const std::string &name)
    {
        std::string out;
        for (char c : name)
            if (c != '.')
                out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }

    std::string linked(const std::string &type, const std::set<std::string> &known)
    {
        return known.count(type) ? "[" + type + "](#" + anchor(type) + ")" : "`" + type + "`";
    }

    std::string links(const Doc &doc, const ojson &schema)
    {
        std::string out;
        for (size_t i = 0; i < doc.json_refs.size(); ++i)
        {
            std::string def;
            schemaRef(doc.json_refs[i], schema, def);
            out += std::string(i ? " or " : " JSON: ") + "[" + (def.empty() ? "pipeline file" : def) + "](" +
                   kPipelineSchemaLink + ")";
            if (!def.empty())
                out += " (`$defs/" + def + "`)";
        }
        if (!doc.json_refs.empty())
            out += ".";
        if (!doc.cel.empty())
            out += " CEL: [" + doc.cel + "](" + kEnvironmentLink + ").";
        return out;
    }

    std::string referencePage()
    {
        const ojson schema = PipelineSchema::generate();
        const auto all = messages();
        std::set<std::string> known;
        for (const auto *m : all)
            known.insert(str(m->name()));
        for (const auto *e : enums())
            known.insert(enumName(e));

        std::ostringstream md;
        md << "# Vurio API, version 1\n\n"
           << "Generated from the definition by the unit test `ApiSpecTest`; do not edit.\n"
           << "Change the descriptions in the definition and run the test with `VURIO_UPDATE_SPEC=1`.\n\n"
           << "The API is gRPC. The definition is protocol buffers version 3, package `"
           << str(definition().file->package()) << "`, published beside\n"
           << "this page as [dedup.proto](dedup.proto); a client in any language is generated from it.\n"
           << "This page covers every service. [README.md](README.md) says how to connect and how to tell\n"
           << "whether a call worked.\n\n"
           << "Text fields that carry structured content say what they follow:\n\n"
           << "- **JSON** fields conform to a definition in the pipeline schema,\n"
           << "  [pipeline.schema.json](" << kPipelineSchemaLink << ") (`" << schema.value("$id", std::string())
           << "`).\n"
           << "- **CEL** fields are conditions in the environment [" << ConditionEngine::kEnvironmentName << "]("
           << kEnvironmentLink << ").\n\n"
           << "So a pipeline file, a chain sent to the API and a condition typed into the app are checked against\n"
           << "one definition of their types.\n\n";

        md << "## Services\n\n";
        for (const auto *service : services())
        {
            md << "### " << str(service->name()) << "\n\n" << docOf(service).text << "\n\n";
            md << "| Call | Takes | Returns | What it does |\n|---|---|---|---|\n";
            for (int i = 0; i < service->method_count(); ++i)
            {
                const gpb::MethodDescriptor *method = service->method(i);
                md << "| `" << str(method->name()) << "` | " << (method->client_streaming() ? "stream of " : "")
                   << linked(str(method->input_type()->name()), known) << " | "
                   << (method->server_streaming() ? "stream of " : "")
                   << linked(str(method->output_type()->name()), known) << " | " << cell(docOf(method).text)
                   << " |\n";
            }
            md << "\n";
        }

        md << "## Messages\n\n";
        for (const auto *message : all)
        {
            md << "### " << str(message->name()) << "\n\n" << docOf(message).text << "\n\n";
            if (message->field_count() == 0)
                continue;
            md << "| # | Field | Type | Meaning |\n|---|---|---|---|\n";
            for (int i = 0; i < message->field_count(); ++i)
            {
                const gpb::FieldDescriptor *field = message->field(i);
                const Doc doc = docOf(field);
                const std::string type = typeName(field);
                md << "| " << field->number() << " | `" << str(field->name()) << "` | "
                   << (repeated(field) ? "list of " : "") << linked(type, known) << " | " << cell(doc.text)
                   << cell(links(doc, schema)) << " |\n";
            }
            md << "\n";
        }

        if (!enums().empty())
            md << "## Enums\n\n";
        for (const auto *e : enums())
        {
            md << "### " << enumName(e) << "\n\n" << docOf(e).text << "\n\n";
            md << "| # | Value | Meaning |\n|---|---|---|\n";
            for (int i = 0; i < e->value_count(); ++i)
                md << "| " << e->value(i)->number() << " | `" << str(e->value(i)->name()) << "` | "
                   << cell(docOf(e->value(i)).text) << " |\n";
            md << "\n";
        }
        return md.str();
    }

    // --- the lock: the shape clients rely on --------------------------------

    ojson lockOf()
    {
        ojson lock = ojson::object();
        lock["note"] = "Generated by the unit test ApiSpecTest from the definition (dedup.proto); do not edit. "
                       "The shape of the published services: what a client compiled against it relies on.";
        lock["package"] = str(definition().file->package());
        ojson svc = ojson::object();
        for (const auto *service : services())
        {
            ojson calls = ojson::object();
            for (int i = 0; i < service->method_count(); ++i)
            {
                const gpb::MethodDescriptor *method = service->method(i);
                // "Request -> Response", with "stream of" where a side streams
                calls[str(method->name())] = std::string(method->client_streaming() ? "stream of " : "") +
                                             str(method->input_type()->name()) + " -> " +
                                             (method->server_streaming() ? "stream of " : "") +
                                             str(method->output_type()->name());
            }
            svc[str(service->name())] = calls;
        }
        lock["services"] = svc;
        ojson msgs = ojson::object();
        for (const auto *message : messages())
        {
            ojson fields = ojson::object();
            for (int i = 0; i < message->field_count(); ++i)
            {
                const gpb::FieldDescriptor *field = message->field(i);
                // "file_path: string", "ids: list of string"
                fields[std::to_string(field->number())] =
                    str(field->name()) + ": " + (repeated(field) ? "list of " : "") + typeName(field);
            }
            msgs[str(message->name())] = fields;
        }
        lock["messages"] = msgs;
        ojson ens = ojson::object();
        for (const auto *e : enums())
        {
            ojson values = ojson::object();
            for (int i = 0; i < e->value_count(); ++i)
                values[std::to_string(e->value(i)->number())] = str(e->value(i)->name());
            ens[enumName(e)] = values;
        }
        lock["enums"] = ens;
        return lock;
    }

    // What in `now` would break a client built against `was`. Additions do not.
    std::vector<std::string> breaks(const ojson &was, const ojson &now)
    {
        std::vector<std::string> out;
        if (was.value("package", std::string()) != now.value("package", std::string()))
            out.push_back("the package changed");
        for (const auto &[service, calls] : was["services"].items())
        {
            if (!now["services"].contains(service))
            {
                out.push_back("service " + service + " was removed");
                continue;
            }
            for (const auto &[call, shape] : calls.items())
            {
                if (!now["services"][service].contains(call))
                    out.push_back(service + "." + call + " was removed");
                else if (now["services"][service][call] != shape)
                    out.push_back(service + "." + call + " takes or returns something else");
            }
        }
        for (const auto &[message, fields] : was["messages"].items())
        {
            if (!now["messages"].contains(message))
            {
                out.push_back("message " + message + " was removed");
                continue;
            }
            for (const auto &[number, field] : fields.items())
            {
                const std::string name = message + " field " + number + " (" + field.get<std::string>() + ")";
                if (!now["messages"][message].contains(number))
                    out.push_back(name + " was removed");
                else if (now["messages"][message][number] != field)
                    out.push_back(name + " changed its name, type or number");
            }
        }
        if (was.contains("enums"))
            for (const auto &[en, values] : was["enums"].items())
            {
                if (!now["enums"].contains(en))
                {
                    out.push_back("enum " + en + " was removed");
                    continue;
                }
                for (const auto &[number, value] : values.items())
                {
                    const std::string name = en + " value " + number + " (" + value.get<std::string>() + ")";
                    if (!now["enums"][en].contains(number))
                        out.push_back(name + " was removed");
                    else if (now["enums"][en][number] != value)
                        out.push_back(name + " was renamed");
                }
            }
        return out;
    }

    std::string apiDir() { return std::string(VURIO_SPEC_DIR) + "/api/v1"; }

    std::string readFile(const std::string &path)
    {
        std::ifstream in(path);
        std::stringstream text;
        text << in.rdbuf();
        return text.str();
    }

    bool updating() { return std::getenv("VURIO_UPDATE_SPEC") != nullptr; }

    void writeFile(const std::string &path, const std::string &text)
    {
        std::filesystem::create_directories(std::filesystem::path(path).parent_path());
        std::ofstream out(path);
        out << text;
    }

    ojson parseFile(const std::string &path)
    {
        std::ifstream in(path);
        return in.good() ? ojson::parse(in, nullptr, false) : ojson();
    }
}

TEST(ApiSpecTest, TheDefinitionIsReadWithItsComments)
{
    ASSERT_NE(definition().file, nullptr) << definition().errors.text;
    ASSERT_EQ(services().size(), kServices.size());
    EXPECT_GT(messages().size(), 120u);
    EXPECT_FALSE(docOf(services()[0]).text.empty());
}

TEST(ApiSpecTest, EveryCallMessageAndFieldIsDescribed)
{
    ASSERT_NE(definition().file, nullptr) << definition().errors.text;
    std::vector<std::string> missing;
    for (const auto *service : services())
    {
        if (docOf(service).text.empty())
            missing.push_back(str(service->name()));
        for (int i = 0; i < service->method_count(); ++i)
            if (docOf(service->method(i)).text.empty())
                missing.push_back(str(service->name()) + "." + str(service->method(i)->name()));
    }
    for (const auto *message : messages())
    {
        if (docOf(message).text.empty())
            missing.push_back(str(message->name()));
        for (int i = 0; i < message->field_count(); ++i)
        {
            const gpb::FieldDescriptor *field = message->field(i);
            if (docOf(field).text.empty())
                missing.push_back(str(message->name()) + "." + str(field->name()));
        }
    }
    for (const auto *e : enums())
    {
        if (docOf(e).text.empty())
            missing.push_back(enumName(e));
        for (int i = 0; i < e->value_count(); ++i)
            if (docOf(e->value(i)).text.empty())
                missing.push_back(enumName(e) + "." + str(e->value(i)->name()));
    }
    std::string list;
    for (const auto &m : missing)
        list += "  " + m + "\n";
    EXPECT_TRUE(missing.empty()) << "no description in src/api/dedup.proto for:\n" << list;
}

TEST(ApiSpecTest, JsonAndCelFieldsPointAtThePipelineSpecification)
{
    ASSERT_NE(definition().file, nullptr) << definition().errors.text;
    const ojson schema = PipelineSchema::generate();
    int json_fields = 0, cel_fields = 0;
    std::set<std::string> defs_used;
    for (const auto *message : messages())
        for (int i = 0; i < message->field_count(); ++i)
        {
            const gpb::FieldDescriptor *field = message->field(i);
            const std::string name = str(message->name()) + "." + str(field->name());
            const Doc doc = docOf(field);
            const bool tagged = !doc.json_refs.empty() || doc.json_none;
            if (carriesJson(field) && !doc.plain_text)
            {
                ++json_fields;
                EXPECT_TRUE(tagged) << name << " carries JSON: say which schema with '@json <ref>' (or '@json none')";
            }
            if (tagged || !doc.cel.empty())
                EXPECT_EQ(field->type(), gpb::FieldDescriptor::TYPE_STRING) << name;
            for (const auto &ref : doc.json_refs)
            {
                std::string def;
                EXPECT_TRUE(schemaRef(ref, schema, def)) << name << ": '" << ref << "' is not in the pipeline schema";
                defs_used.insert(def);
            }
            if (!doc.cel.empty())
            {
                ++cel_fields;
                EXPECT_EQ(doc.cel, ConditionEngine::kEnvironmentName) << name;
            }
        }
    EXPECT_GE(json_fields, 12);
    EXPECT_EQ(cel_fields, 1);
    // The three shapes the API carries.
    EXPECT_TRUE(defs_used.count(""));
    EXPECT_TRUE(defs_used.count("chain"));
    EXPECT_TRUE(defs_used.count("document"));
}

TEST(ApiSpecTest, TheReferencePageIsWhatTheDefinitionGenerates)
{
    ASSERT_NE(definition().file, nullptr) << definition().errors.text;
    const std::string path = apiDir() + "/reference.md";
    const std::string generated = referencePage();
    if (updating())
        writeFile(path, generated);
    EXPECT_EQ(readFile(path), generated)
        << "spec/api/v1/reference.md is out of date; run this test once with VURIO_UPDATE_SPEC=1";
}

// API-FIX-1: the definition is published with the pages made from it, so
// a reader of the spec folder alone can generate a client.
TEST(ApiSpecTest, TheDefinitionIsPublishedWithTheSpec)
{
    const std::string source = readFile(std::string(VURIO_API_PROTO_DIR) + "/dedup.proto");
    ASSERT_FALSE(source.empty());
    const std::string path = apiDir() + "/dedup.proto";
    if (updating())
        writeFile(path, source);
    EXPECT_EQ(readFile(path), source)
        << "spec/api/v1/dedup.proto is not the definition; run this test once with VURIO_UPDATE_SPEC=1";
}

// API-FIX-1: the spec folder stands alone. Someone handed only that
// folder must not be sent to a file outside it for a rule.
TEST(ApiSpecTest, TheSpecPointsAtNothingOutsideItself)
{
    std::vector<std::string> found;
    for (const auto &entry : std::filesystem::recursive_directory_iterator(VURIO_SPEC_DIR))
    {
        if (!entry.is_regular_file())
            continue;
        const std::string ext = entry.path().extension().string();
        if (ext != ".md" && ext != ".json" && ext != ".yaml")
            continue;
        const std::string text = readFile(entry.path().string());
        for (const char *outside : {"docs/", "src/", "include/", "tests/", "TODO.md"})
            if (text.find(outside) != std::string::npos)
                found.push_back(entry.path().filename().string() + " names " + outside);
    }
    std::string all;
    for (const auto &f : found)
        all += f + "\n";
    EXPECT_TRUE(found.empty()) << all;
}

TEST(ApiSpecTest, AChangeThatBreaksAClientIsRefused)
{
    ASSERT_NE(definition().file, nullptr) << definition().errors.text;
    const std::string path = apiDir() + "/api.lock.json";
    const ojson now = lockOf();
    const ojson was = parseFile(path);
    const bool first = !was.is_object();
    const std::vector<std::string> broken = first ? std::vector<std::string>{} : breaks(was, now);
    std::string list;
    for (const auto &b : broken)
        list += "  " + b + "\n";
    if (updating() && (broken.empty() || std::getenv("VURIO_ALLOW_BREAKING") != nullptr))
        writeFile(path, now.dump(2) + "\n");
    EXPECT_TRUE(broken.empty()) << "this would break a client built against spec/api/v1:\n"
                                << list
                                << "Add a new field or call instead. If the break is intended, run with "
                                   "VURIO_UPDATE_SPEC=1 VURIO_ALLOW_BREAKING=1.";
    EXPECT_EQ(parseFile(path), now)
        << "spec/api/v1/api.lock.json is out of date; run this test once with VURIO_UPDATE_SPEC=1";

    // The comparison itself: additions pass, everything else is a break.
    ojson more = now;
    more["messages"]["Recipe"]["99"] = "extra: string";
    more["services"]["RecipesService"]["NewCall"] = "Empty -> Empty";
    EXPECT_TRUE(breaks(now, more).empty());
    ojson removed = now;
    removed["messages"]["Recipe"].erase("4");
    removed["services"]["RecipesService"].erase("ApplyRecipe");
    EXPECT_EQ(breaks(now, removed).size(), 2u);
    ojson retyped = now;
    retyped["messages"]["Recipe"]["5"] = "node_count: int64";
    retyped["messages"]["Recipe"]["2"] = "title: string";
    retyped["services"]["PreviewService"]["RenderPreview"] = "RenderPreviewRequest -> stream of PreviewFrame";
    EXPECT_EQ(breaks(now, retyped).size(), 3u);
    // Enum values: one added passes; one removed or renamed is a break.
    ASSERT_TRUE(now["enums"].contains("DuplicateGroupUpdate.UpdateType"));
    ojson enums = now;
    enums["enums"]["DuplicateGroupUpdate.UpdateType"]["99"] = "NEW";
    EXPECT_TRUE(breaks(now, enums).empty());
    enums["enums"]["DuplicateGroupUpdate.UpdateType"]["0"] = "RENAMED";
    enums["enums"]["DuplicateGroupUpdate.UpdateType"].erase("1");
    EXPECT_EQ(breaks(now, enums).size(), 2u);
}

// What the API points at is what the server reads and writes.
TEST(ApiSpecTest, WhatTheServerWritesConformsToTheSchemas)
{
    const ojson schema = PipelineSchema::generate();
    std::set<std::string> unsupported;
    MiniJsonSchema::unsupportedKeywords(schema, unsupported);
    std::string names;
    for (const auto &k : unsupported)
        names += k + " ";
    ASSERT_TRUE(unsupported.empty()) << "the schema uses keywords tests/unit/mini_json_schema.hpp does not check: "
                                     << names;
    const ojson &chain_schema = schema["$defs"]["chain"];
    const ojson &document_schema = schema["$defs"]["document"];

    // Pipeline files: the four starters and the published example.
    std::vector<std::string> files;
    for (const auto &entry : std::filesystem::directory_iterator(VURIO_RECIPE_ASSETS_DIR))
        if (entry.path().extension() == ".json")
            files.push_back(entry.path().string());
    files.push_back(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/adaptive_develop.vurio-pipeline.json");
    // CAP-1b: a pipeline with parameters; its chain carries each
    // parameter's declaration in the drivers that follow it.
    files.push_back(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/parametric_print.vurio-pipeline.json");
    files.push_back(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/landscape_punch.vurio-pipeline.json");
    files.push_back(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/window_light.vurio-pipeline.json");
    files.push_back(std::string(VURIO_SPEC_DIR) + "/pipeline/v1/examples/teal_amber_lut.vurio-pipeline.json");
    ASSERT_GE(files.size(), 6u);
    for (const auto &path : files)
    {
        const ojson file = parseFile(path);
        ASSERT_TRUE(file.is_object()) << path;
        std::vector<std::string> errors;
        EXPECT_TRUE(MiniJsonSchema::validate(schema, schema, file, "", errors))
            << path << "\n"
            << MiniJsonSchema::joined(errors);

        // The chain each becomes (what Recipe.chain_json carries), and the
        // document a photograph it is applied to is saved as.
        std::vector<RecipeStore::FileEntry> entries;
        std::string error;
        ASSERT_TRUE(RecipeStore::fileEntries(nlohmann::json::parse(file.dump()), entries, error)) << error;
        for (const auto &entry : entries)
        {
            ASSERT_TRUE(entry.error.empty()) << entry.error;
            errors.clear();
            EXPECT_TRUE(MiniJsonSchema::validate(schema, chain_schema, ojson::parse(entry.chain.dump()), "", errors))
                << path << " as a chain\n"
                << MiniJsonSchema::joined(errors);

            AdjustmentDocument doc;
            doc.chain = entry.chain;
            RenderPlan plan;
            ASSERT_TRUE(doc.compile(ToolRegistry::instance(), plan, error)) << error;
            doc.history = nlohmann::json{{"index", 0},
                                         {"steps", nlohmann::json::array({nlohmann::json{
                                                       {"at", "2026-12-20T10:00:00Z"}, {"label", "Apply"}, {"chain", doc.chain}}})}};
            const ojson written = ojson::parse(doc.serialize());
            errors.clear();
            EXPECT_TRUE(MiniJsonSchema::validate(schema, document_schema, written, "", errors))
                << path << " as a document\n"
                << MiniJsonSchema::joined(errors);
            EXPECT_TRUE(written["chain"].is_array() && written.contains("history"));
        }
    }

    // And the schemas do refuse what is wrong.
    const auto refused = [&](const ojson &target, const std::string &text, const std::string &expect) {
        std::vector<std::string> errors;
        const bool ok = MiniJsonSchema::validate(schema, target, ojson::parse(text), "", errors);
        const std::string all = MiniJsonSchema::joined(errors);
        EXPECT_FALSE(ok) << text;
        EXPECT_NE(all.find(expect), std::string::npos) << text << "\n" << all;
    };
    refused(chain_schema, R"([{"tool":"grain","params":{"version":1,"amout":0.2}}])", "amout");
    refused(chain_schema, R"([{"tool":"grain","params":{"version":1,"amount":7}}])", "maximum");
    refused(chain_schema, R"([{"tool":"sparkle","params":{}}])", "none of the allowed kinds");
    refused(chain_schema, R"([{"tool":"exposure","params":{"version":1,"ev":0.1},"blend":"sideways"}])", "allowed values");
    refused(chain_schema,
            R"([{"tool":"split","lanes":[{"steps":[{"tool":"grain","params":{"version":1,"amount":0.1}}],
                 "mask":{"components":[{"source":"luminance","params":{"version":1,"low":0.1}}]}}]}])",
            "low");
    refused(chain_schema, R"([{"tool":"grain","params":{"version":1,"amount":0.2},"when":5}])", "type string");
    refused(document_schema, R"({"format":"vurio-adjustments","version":2})", "chain");
    refused(document_schema, R"({"format":"something-else","version":2,"chain":[]})", "vurio-adjustments");
    refused(schema, R"({"format":"vurio-pipeline","version":1,"pipelines":[{"name":"x","nodes":[
                {"tool":"grain","params":{"version":1,"amount":0.2}}],"edges":[{"from":"in","to":"out"}]}]})",
            "'id'");
}
