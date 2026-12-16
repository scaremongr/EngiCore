using System;
using System.Diagnostics;
using System.IO;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Core
{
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
