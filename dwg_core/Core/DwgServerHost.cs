using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
    /// <summary>
    /// F05 versioned protocol capabilities & action allowlists shared between CLI, server ping, and tests.
    /// </summary>
    internal static class DwgProtocolInfo
    {
        public const string ProtocolVersion = "1.0";
        public const int SchemaVersion = 1;

        public static readonly string[] ReadOps =
        {
            "inspect", "inspect_block_inserts", "audit", "render", "render_region",
            "render_interactive_scene", "render_interactive_tile", "export_vector",
            "query_spatial", "extract_topology", "detect_clashes", "audit_deep",
            "diff_drawings", "inspect_ifc", "coordinate_drawings", "analyze_mep_network",
            "extract_block_catalog", "extract_boq_takeoff", "evaluate_drawing_quality",
            "capabilities", "self_test"
        };

        public static readonly string[] WriteOps =
        {
            "edit_attributes", "replace_text", "fix_layers", "create_sample",
            "build_drawing", "modify_geometry", "cleanup_geometry",
            "add_revision_clouds", "import_vector_pdf", "convert_ifc_to_dwg",
            "import_gis_to_dwg", "publish_dwg_album", "auto_dimension_drawing", "merge_pdf"
        };

        public static readonly string[] AllowedModifyActions =
        {
            "add", "delete", "erase", "remove", "move", "translate",
            "rotate", "scale", "mirror", "copy", "array",
            "set_properties", "change_properties", "stretch", "offset",
            "clip_to_polygon", "trim_to_polygon", "clip",
            "match_properties", "clone_style", "resolve_overlaps",
            "attach_xref", "bind_xref", "detach_xref", "fix_xref_paths",
            "run_script", "cad_script", "script"
        };

        public static readonly string[] Capabilities =
        {
            "ping", "capabilities", "structured_block_inserts",
            "modify_geometry", "diff_drawings", "batch"
        };

        public static JObject BuildCapabilitiesPayload()
        {
            return new JObject
            {
                ["protocol_version"] = ProtocolVersion,
                ["schema_version"] = SchemaVersion,
                ["read_ops"] = new JArray(ReadOps),
                ["write_ops"] = new JArray(WriteOps),
                ["modify_actions"] = new JArray(AllowedModifyActions),
                ["capabilities"] = new JArray(Capabilities)
            };
        }

        public static void ValidateModifyGeometryActions(JObject req)
        {
            if (req == null) return;
            var ops = req["operations"] as JArray;
            if (ops == null) return;
            var allowed = new System.Collections.Generic.HashSet<string>(AllowedModifyActions, StringComparer.OrdinalIgnoreCase);
            foreach (var token in ops)
            {
                if (!(token is JObject opObj)) continue;
                string act = (opObj.Value<string>("action") ?? opObj.Value<string>("op") ?? "").Trim().ToLowerInvariant();
                if (!string.IsNullOrEmpty(act) && !allowed.Contains(act))
                {
                    throw new ArgumentException($"Несовместимое действие записи modify_geometry: '{act}'.");
                }
            }
        }
    }

    /// <summary>
    /// Persistent JSON-Lines server mode (AiDwgCore.exe --server) over UTF-8 stdin/stdout.
    /// Keeps JIT-compiled code and LRU DocumentSessionCache warm in memory so chains of
    /// 10-20 CAD inspection/generation/editing/rendering steps complete in milliseconds.
    /// </summary>
    internal static class DwgServerHost
    {
        public static int RunLoop(Func<JObject, DocumentSessionCache, JObject> dispatcher)
        {
            var utf8NoBom = new UTF8Encoding(false);
            Console.InputEncoding = utf8NoBom;
            Console.OutputEncoding = utf8NoBom;

            // Keep an explicit reference to original stdout stream so accidental Console.WriteLine
            // inside third-party libraries cannot corrupt the JSON-Lines framing if redirected.
            var outWriter = new StreamWriter(Console.OpenStandardOutput(), utf8NoBom) { AutoFlush = true };
            var inReader = new StreamReader(Console.OpenStandardInput(), utf8NoBom);
            Console.SetOut(TextWriter.Null);

            // Allow up to 80 parsed documents (bounded by 512 MB RAM budget) so complex multi-XRef
            // drawings (40-60 XRefs + host DWG) stay warm in memory without LRU thrashing.
            var cache = new DocumentSessionCache(80, 512L * 1024L * 1024L);

            string line;
            while ((line = inReader.ReadLine()) != null)
            {
                if (string.IsNullOrWhiteSpace(line))
                    continue;

                string reqId = null;
                var sw = Stopwatch.StartNew();
                JObject response;
                bool shouldExit = false;

                try
                {
                    var req = JObject.Parse(line);
                    reqId = req.Value<string>("id");
                    string op = (req.Value<string>("op") ?? "").Trim().ToLowerInvariant();

                    if (op == "ping")
                    {
                        response = new JObject
                        {
                            ["ok"] = true,
                            ["result"] = new JObject
                            {
                                ["pong"] = true,
                                ["protocol_version"] = DwgProtocolInfo.ProtocolVersion,
                                ["schema_version"] = DwgProtocolInfo.SchemaVersion,
                                ["capabilities"] = new JArray(DwgProtocolInfo.Capabilities),
                                ["cached_docs"] = cache.Count,
                                ["cache_hits"] = cache.CacheHits,
                                ["cache_misses"] = cache.CacheMisses
                            }
                        };
                    }
                    else if (op == "cache_clear")
                    {
                        cache.Clear();
                        response = new JObject
                        {
                            ["ok"] = true,
                            ["result"] = new JObject { ["cleared"] = true }
                        };
                    }
                    else if (op == "shutdown" || op == "quit" || op == "exit")
                    {
                        cache.Clear();
                        shouldExit = true;
                        response = new JObject
                        {
                            ["ok"] = true,
                            ["result"] = new JObject { ["shutdown"] = true }
                        };
                    }
                    else
                    {
                        var result = dispatcher(req, cache);
                        response = new JObject
                        {
                            ["ok"] = true,
                            ["result"] = result
                        };
                    }
                }
                catch (Exception ex)
                {
                    response = new JObject
                    {
                        ["ok"] = false,
                        ["error"] = ex.Message
                    };
                }

                sw.Stop();
                if (!string.IsNullOrEmpty(reqId))
                    response["id"] = reqId;
                response["elapsed_ms"] = sw.ElapsedMilliseconds;

                outWriter.WriteLine(response.ToString(Formatting.None));
                if (shouldExit)
                    break;
            }

            return 0;
        }
    }
}
