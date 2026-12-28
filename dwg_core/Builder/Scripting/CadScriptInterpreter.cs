using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Linq;
using System.Text;
using Newtonsoft.Json;
using Newtonsoft.Json.Linq;

namespace AiDwgCore.Builder.Scripting
{
    /// <summary>
    /// Diagnostic exception thrown on syntax, runtime, or sandbox-limit violations inside cad_script,
    /// carrying exact line/column and source line snippet so an LLM fixes any bug in 1 turn.
    /// </summary>
    internal sealed class CadScriptException : Exception
    {
        public int Line { get; }
        public int Column { get; }
        public string Snippet { get; }
        public bool IsSandboxLimit { get; }

        public CadScriptException(string message, int line = 0, int col = 0, string snippet = null, bool isSandboxLimit = false)
            : base(FormatMsg(message, line, col, snippet))
        {
            Line = line;
            Column = col;
            Snippet = snippet;
            IsSandboxLimit = isSandboxLimit;
        }

        private static string FormatMsg(string msg, int line, int col, string snippet)
        {
            if (line <= 0) return msg;
            string loc = col > 0 ? $"строка {line}, столбец {col}" : $"строка {line}";
            if (!string.IsNullOrWhiteSpace(snippet))
                return $"{msg} ({loc}: `{snippet.Trim()}`)";
            return $"{msg} ({loc})";
        }
    }

    internal delegate object NativeScriptFunc(List<object> args);

    internal sealed class ScriptClosure
    {
        public string Name;
        public List<ParamSpec> Params;
        public List<Stmt> Body;
        public Expr ExprBody; // for arrow functions `x => x * 2`
        public ScriptEnv ClosureEnv;
    }

    internal struct ParamSpec
    {
        public string Name;
        public Expr DefaultExpr;
    }

    internal sealed class ScriptEnv
    {
        private readonly Dictionary<string, object> _vars = new Dictionary<string, object>(StringComparer.Ordinal);
        public ScriptEnv Parent { get; }

        public ScriptEnv(ScriptEnv parent = null)
        {
            Parent = parent;
        }

        public void Define(string name, object val)
        {
            _vars[name] = val;
        }

        public bool TryGet(string name, out object val)
        {
            if (_vars.TryGetValue(name, out val)) return true;
            if (Parent != null) return Parent.TryGet(name, out val);
            val = null;
            return false;
        }

        public void Assign(string name, object val)
        {
            if (_vars.ContainsKey(name))
            {
                _vars[name] = val;
                return;
            }
            if (Parent != null && Parent.AssignIfExists(name, val))
                return;
            // Implicitly define in current scope if undeclared (JS sloppy convenience for LLMs)
            _vars[name] = val;
        }

        private bool AssignIfExists(string name, object val)
        {
            if (_vars.ContainsKey(name))
            {
                _vars[name] = val;
                return true;
            }
            return Parent != null && Parent.AssignIfExists(name, val);
        }
    }

    // ========================== TOKENS & LEXER ==========================

    internal enum TokKind
    {
        Eof, Number, String, Template, Ident,
        LParen, RParen, LBrace, RBrace, LBracket, RBracket,
        Comma, Semi, Dot, Colon, Question, Arrow, Spread,
        Plus, Minus, Star, Slash, Percent, StarStar,
        PlusPlus, MinusMinus,
        Eq, PlusEq, MinusEq, StarEq, SlashEq, PercentEq,
        EqEq, EqEqEq, BangEq, BangEqEq,
        Lt, LtEq, Gt, GtEq,
        AndAnd, OrOr, Bang,
        QuestionDot, QuestionQuestion,
        Amp, Pipe, Caret, Tilde, Shl, Shr, UShr,
        KwLet, KwConst, KwVar, KwFunction, KwReturn,
        KwIf, KwElse, KwFor, KwOf, KwIn, KwWhile, KwDo, KwSwitch, KwCase, KwDefault, KwBreak, KwContinue,
        KwTry, KwCatch, KwFinally, KwThrow,
        KwTrue, KwFalse, KwNull, KwUndefined, KwNew, KwTypeof
    }

    internal struct Token
    {
        public TokKind Kind;
        public string Text;
        public double NumValue;
        public int Line;
        public int Col;
        public bool PrecededByNewline;
    }

    internal sealed class CadScriptLexer
    {
        private readonly string _src;
        private readonly string[] _lines;
        private int _pos;
        private int _line = 1;
        private int _col = 1;

        public CadScriptLexer(string src)
        {
            _src = src ?? "";
            _lines = _src.Replace("\r\n", "\n").Split('\n');
        }

        public string GetSourceLine(int line)
        {
            if (line >= 1 && line <= _lines.Length) return _lines[line - 1];
            return "";
        }

        private char Peek(int offset = 0)
        {
            int idx = _pos + offset;
            return idx < _src.Length ? _src[idx] : '\0';
        }

        private char Advance()
        {
            char c = _src[_pos++];
            if (c == '\n') { _line++; _col = 1; }
            else _col++;
            return c;
        }

        public List<Token> Tokenize()
        {
            var tokens = new List<Token>(256);
            bool sawNewline = false;

            while (_pos < _src.Length)
            {
                char c = Peek();
                if (c == ' ' || c == '\t' || c == '\r') { Advance(); continue; }
                if (c == '\n') { Advance(); sawNewline = true; continue; }

                // Line comments: // or # (Python-friendly!)
                if ((c == '/' && Peek(1) == '/') || c == '#')
                {
                    while (_pos < _src.Length && Peek() != '\n') Advance();
                    continue;
                }
                // Block comments: /* ... */
                if (c == '/' && Peek(1) == '*')
                {
                    Advance(); Advance();
                    while (_pos < _src.Length && !(Peek() == '*' && Peek(1) == '/'))
                    {
                        if (Peek() == '\n') sawNewline = true;
                        Advance();
                    }
                    if (_pos < _src.Length) { Advance(); Advance(); }
                    continue;
                }

                int tLine = _line, tCol = _col;
                bool nl = sawNewline;
                sawNewline = false;

                // Number
                if (char.IsDigit(c) || (c == '.' && char.IsDigit(Peek(1))))
                {
                    tokens.Add(ReadNumber(tLine, tCol, nl));
                    continue;
                }

                // String literal
                if (c == '"' || c == '\'')
                {
                    tokens.Add(ReadString(c, tLine, tCol, nl));
                    continue;
                }

                // Template literal `...${expr}...`
                if (c == '`')
                {
                    tokens.Add(ReadTemplate(tLine, tCol, nl));
                    continue;
                }

                // Identifier / Keyword
                if (char.IsLetter(c) || c == '_' || c == '$')
                {
                    tokens.Add(ReadIdent(tLine, tCol, nl));
                    continue;
                }

                // Multi-char & single-char operators
                tokens.Add(ReadOperator(tLine, tCol, nl));
            }

            tokens.Add(new Token { Kind = TokKind.Eof, Text = "", Line = _line, Col = _col, PrecededByNewline = true });
            return tokens;
        }

        private Token ReadNumber(int line, int col, bool nl)
        {
            int start = _pos;
            if (Peek() == '0' && (Peek(1) == 'x' || Peek(1) == 'X'))
            {
                Advance(); Advance();
                int hexStart = _pos;
                while (IsHex(Peek())) Advance();
                string hex = _src.Substring(hexStart, _pos - hexStart);
                long lv = Convert.ToInt64(string.IsNullOrEmpty(hex) ? "0" : hex, 16);
                return new Token { Kind = TokKind.Number, Text = _src.Substring(start, _pos - start), NumValue = lv, Line = line, Col = col, PrecededByNewline = nl };
            }
            while (char.IsDigit(Peek()) || Peek() == '_') Advance();
            if (Peek() == '.' && char.IsDigit(Peek(1)))
            {
                Advance();
                while (char.IsDigit(Peek()) || Peek() == '_') Advance();
            }
            if (Peek() == 'e' || Peek() == 'E')
            {
                Advance();
                if (Peek() == '+' || Peek() == '-') Advance();
                while (char.IsDigit(Peek())) Advance();
            }
            string raw = _src.Substring(start, _pos - start).Replace("_", "");
            double val;
            if (!double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out val))
                throw new CadScriptException($"Некорректное число '{raw}'", line, col, GetSourceLine(line));
            return new Token { Kind = TokKind.Number, Text = raw, NumValue = val, Line = line, Col = col, PrecededByNewline = nl };
        }

        private static bool IsHex(char c) =>
            (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');

        private Token ReadString(char quote, int line, int col, bool nl)
        {
            Advance(); // opening quote
            var sb = new StringBuilder();
            while (_pos < _src.Length && Peek() != quote)
            {
                char ch = Advance();
                if (ch == '\\' && _pos < _src.Length)
                {
                    char esc = Advance();
                    switch (esc)
                    {
                        case 'n': sb.Append('\n'); break;
                        case 'r': sb.Append('\r'); break;
                        case 't': sb.Append('\t'); break;
                        case '\\': sb.Append('\\'); break;
                        case '"': sb.Append('"'); break;
                        case '\'': sb.Append('\''); break;
                        case '`': sb.Append('`'); break;
                        case 'u':
                            if (_pos + 4 <= _src.Length)
                            {
                                string hx = _src.Substring(_pos, 4);
                                if (int.TryParse(hx, NumberStyles.HexNumber, CultureInfo.InvariantCulture, out int code))
                                {
                                    sb.Append((char)code);
                                    for (int k = 0; k < 4; k++) Advance();
                                }
                            }
                            break;
                        default: sb.Append(esc); break;
                    }
                }
                else
                {
                    sb.Append(ch);
                }
            }
            if (_pos >= _src.Length)
                throw new CadScriptException("Незакрытая строковая константа", line, col, GetSourceLine(line));
            Advance(); // closing quote
            return new Token { Kind = TokKind.String, Text = sb.ToString(), Line = line, Col = col, PrecededByNewline = nl };
        }

        private Token ReadTemplate(int line, int col, bool nl)
        {
            Advance(); // opening `
            var sb = new StringBuilder();
            int braceDepth = 0;
            while (_pos < _src.Length)
            {
                char ch = Peek();
                if (ch == '`' && braceDepth == 0)
                {
                    Advance();
                    return new Token { Kind = TokKind.Template, Text = sb.ToString(), Line = line, Col = col, PrecededByNewline = nl };
                }
                if (ch == '\\' && braceDepth == 0 && _pos + 1 < _src.Length)
                {
                    sb.Append(Advance());
                    sb.Append(Advance());
                    continue;
                }
                if (ch == '$' && Peek(1) == '{')
                {
                    braceDepth++;
                    sb.Append(Advance());
                    sb.Append(Advance());
                    continue;
                }
                if (ch == '{' && braceDepth > 0) braceDepth++;
                else if (ch == '}' && braceDepth > 0) braceDepth--;
                sb.Append(Advance());
            }
            throw new CadScriptException("Незакрытый шаблонный литерал (`...`)", line, col, GetSourceLine(line));
        }

        private Token ReadIdent(int line, int col, bool nl)
        {
            int start = _pos;
            while (_pos < _src.Length && (char.IsLetterOrDigit(Peek()) || Peek() == '_' || Peek() == '$'))
                Advance();
            string s = _src.Substring(start, _pos - start);
            TokKind kind = TokKind.Ident;
            switch (s)
            {
                case "let": kind = TokKind.KwLet; break;
                case "const": kind = TokKind.KwConst; break;
                case "var": kind = TokKind.KwVar; break;
                case "function": kind = TokKind.KwFunction; break;
                case "return": kind = TokKind.KwReturn; break;
                case "if": kind = TokKind.KwIf; break;
                case "else": kind = TokKind.KwElse; break;
                case "for": kind = TokKind.KwFor; break;
                case "of": kind = TokKind.KwOf; break;
                case "in": kind = TokKind.KwIn; break;
                case "while": kind = TokKind.KwWhile; break;
                case "do": kind = TokKind.KwDo; break;
                case "switch": kind = TokKind.KwSwitch; break;
                case "case": kind = TokKind.KwCase; break;
                case "default": kind = TokKind.KwDefault; break;
                case "break": kind = TokKind.KwBreak; break;
                case "continue": kind = TokKind.KwContinue; break;
                case "try": kind = TokKind.KwTry; break;
                case "catch": kind = TokKind.KwCatch; break;
                case "finally": kind = TokKind.KwFinally; break;
                case "throw": kind = TokKind.KwThrow; break;
                case "true": case "True": kind = TokKind.KwTrue; break;
                case "false": case "False": kind = TokKind.KwFalse; break;
                case "null": case "None": kind = TokKind.KwNull; break;
                case "undefined": kind = TokKind.KwUndefined; break;
                case "new": kind = TokKind.KwNew; break;
                case "typeof": kind = TokKind.KwTypeof; break;
            }
            return new Token { Kind = kind, Text = s, Line = line, Col = col, PrecededByNewline = nl };
        }

        private Token ReadOperator(int line, int col, bool nl)
        {
            char c = Advance();
            char n1 = Peek();
            char n2 = Peek(1);

            Token Make(TokKind k, string t) => new Token { Kind = k, Text = t, Line = line, Col = col, PrecededByNewline = nl };

            switch (c)
            {
                case '(': return Make(TokKind.LParen, "(");
                case ')': return Make(TokKind.RParen, ")");
                case '{': return Make(TokKind.LBrace, "{");
                case '}': return Make(TokKind.RBrace, "}");
                case '[': return Make(TokKind.LBracket, "[");
                case ']': return Make(TokKind.RBracket, "]");
                case ',': return Make(TokKind.Comma, ",");
                case ';': return Make(TokKind.Semi, ";");
                case ':': return Make(TokKind.Colon, ":");
                case '?':
                    if (n1 == '?') { Advance(); return Make(TokKind.QuestionQuestion, "??"); }
                    if (n1 == '.' && !char.IsDigit(n2)) { Advance(); return Make(TokKind.QuestionDot, "?."); }
                    return Make(TokKind.Question, "?");
                case '.':
                    if (n1 == '.' && n2 == '.') { Advance(); Advance(); return Make(TokKind.Spread, "..."); }
                    return Make(TokKind.Dot, ".");
                case '+':
                    if (n1 == '+') { Advance(); return Make(TokKind.PlusPlus, "++"); }
                    if (n1 == '=') { Advance(); return Make(TokKind.PlusEq, "+="); }
                    return Make(TokKind.Plus, "+");
                case '-':
                    if (n1 == '-') { Advance(); return Make(TokKind.MinusMinus, "--"); }
                    if (n1 == '=') { Advance(); return Make(TokKind.MinusEq, "-="); }
                    return Make(TokKind.Minus, "-");
                case '*':
                    if (n1 == '*') { Advance(); return Make(TokKind.StarStar, "**"); }
                    if (n1 == '=') { Advance(); return Make(TokKind.StarEq, "*="); }
                    return Make(TokKind.Star, "*");
                case '/':
                    if (n1 == '=') { Advance(); return Make(TokKind.SlashEq, "/="); }
                    return Make(TokKind.Slash, "/");
                case '%':
                    if (n1 == '=') { Advance(); return Make(TokKind.PercentEq, "%="); }
                    return Make(TokKind.Percent, "%");
                case '=':
                    if (n1 == '>') { Advance(); return Make(TokKind.Arrow, "=>"); }
                    if (n1 == '=' && n2 == '=') { Advance(); Advance(); return Make(TokKind.EqEqEq, "==="); }
                    if (n1 == '=') { Advance(); return Make(TokKind.EqEq, "=="); }
                    return Make(TokKind.Eq, "=");
                case '!':
                    if (n1 == '=' && n2 == '=') { Advance(); Advance(); return Make(TokKind.BangEqEq, "!=="); }
                    if (n1 == '=') { Advance(); return Make(TokKind.BangEq, "!="); }
                    return Make(TokKind.Bang, "!");
                case '<':
                    if (n1 == '<') { Advance(); return Make(TokKind.Shl, "<<"); }
                    if (n1 == '=') { Advance(); return Make(TokKind.LtEq, "<="); }
                    return Make(TokKind.Lt, "<");
                case '>':
                    if (n1 == '>' && n2 == '>') { Advance(); Advance(); return Make(TokKind.UShr, ">>>"); }
                    if (n1 == '>') { Advance(); return Make(TokKind.Shr, ">>"); }
                    if (n1 == '=') { Advance(); return Make(TokKind.GtEq, ">="); }
                    return Make(TokKind.Gt, ">");
                case '&':
                    if (n1 == '&') { Advance(); return Make(TokKind.AndAnd, "&&"); }
                    return Make(TokKind.Amp, "&");
                case '|':
                    if (n1 == '|') { Advance(); return Make(TokKind.OrOr, "||"); }
                    return Make(TokKind.Pipe, "|");
                case '^':
                    return Make(TokKind.Caret, "^");
                case '~':
                    return Make(TokKind.Tilde, "~");
            }
            throw new CadScriptException($"Неожиданный символ '{c}'", line, col, GetSourceLine(line));
        }
    }

    // ========================== AST NODES ==========================

    internal abstract class DestructPattern { }
    internal sealed class IdentPattern : DestructPattern { public string Name; }
    internal sealed class ArrayPatternElem { public DestructPattern Pattern; public Expr DefaultExpr; public bool IsRest; }
    internal sealed class ArrayPattern : DestructPattern { public List<ArrayPatternElem> Elements = new List<ArrayPatternElem>(); }
    internal sealed class ObjPatternProp { public string Key; public DestructPattern Target; public Expr DefaultExpr; public bool IsRest; }
    internal sealed class ObjPattern : DestructPattern { public List<ObjPatternProp> Props = new List<ObjPatternProp>(); }

    internal abstract class Stmt { public int Line; }
    internal sealed class BlockStmt : Stmt { public List<Stmt> Stmts = new List<Stmt>(); }
    internal sealed class ExprStmt : Stmt { public Expr Expr; }
    internal sealed class VarDeclStmt : Stmt
    {
        public string Name;
        public DestructPattern Pattern;
        public Expr Init;
    }
    internal sealed class MultiVarDeclStmt : Stmt { public List<VarDeclStmt> Decls = new List<VarDeclStmt>(); }
    internal sealed class FuncDeclStmt : Stmt { public string Name; public List<ParamSpec> Params; public List<Stmt> Body; }
    internal sealed class IfStmt : Stmt { public Expr Cond; public Stmt Then; public Stmt Else; }
    internal sealed class WhileStmt : Stmt { public Expr Cond; public Stmt Body; }
    internal sealed class DoWhileStmt : Stmt { public Stmt Body; public Expr Cond; }
    internal sealed class SwitchCase { public Expr Test; public List<Stmt> Stmts = new List<Stmt>(); }
    internal sealed class SwitchStmt : Stmt { public Expr Discriminant; public List<SwitchCase> Cases = new List<SwitchCase>(); }
    internal sealed class ForStmt : Stmt { public Stmt Init; public Expr Cond; public Expr Update; public Stmt Body; }
    internal sealed class ForOfStmt : Stmt
    {
        public string VarName;
        public DestructPattern Pattern;
        public bool IsForIn;
        public Expr Iterable;
        public Stmt Body;
    }
    internal sealed class ReturnStmt : Stmt { public Expr Value; }
    internal sealed class BreakStmt : Stmt { }
    internal sealed class ContinueStmt : Stmt { }
    internal sealed class ThrowStmt : Stmt { public Expr Value; }
    internal sealed class TryStmt : Stmt
    {
        public BlockStmt TryBlock;
        public string CatchVar;
        public BlockStmt CatchBlock;
        public BlockStmt FinallyBlock;
    }

    internal abstract class Expr { public int Line; }
    internal sealed class LiteralExpr : Expr { public object Value; }
    internal sealed class IdentExpr : Expr { public string Name; }
    internal sealed class ArrayExpr : Expr { public List<Expr> Elements = new List<Expr>(); public List<bool> IsSpread = new List<bool>(); }
    internal sealed class ObjectExpr : Expr { public List<KeyValuePair<string, Expr>> Props = new List<KeyValuePair<string, Expr>>(); }
    internal sealed class TemplateExpr : Expr { public List<Expr> Parts = new List<Expr>(); }
    internal sealed class UnaryExpr : Expr { public TokKind Op; public Expr Operand; }
    internal sealed class BinaryExpr : Expr { public TokKind Op; public Expr Left; public Expr Right; }
    internal sealed class TernaryExpr : Expr { public Expr Cond; public Expr Then; public Expr Else; }
    internal sealed class AssignExpr : Expr { public TokKind Op; public Expr Target; public Expr Value; }
    internal sealed class UpdateExpr : Expr { public TokKind Op; public Expr Target; public bool Prefix; }
    internal sealed class MemberExpr : Expr { public Expr Obj; public string Prop; public bool Optional; }
    internal sealed class IndexExpr : Expr { public Expr Obj; public Expr Index; public bool Optional; }
    internal sealed class CallExpr : Expr { public Expr Callee; public List<Expr> Args = new List<Expr>(); public List<bool> IsSpread = new List<bool>(); public bool Optional; }
    internal sealed class OptionalChainExpr : Expr { public Expr Inner; }
    internal sealed class FuncExpr : Expr { public string Name; public List<ParamSpec> Params; public List<Stmt> Body; public Expr ExprBody; }

    // ========================== PARSER ==========================

    internal sealed class CadScriptParser
    {
        private readonly List<Token> _tokens;
        private readonly CadScriptLexer _lexer;
        private int _idx;

        public CadScriptParser(List<Token> tokens, CadScriptLexer lexer)
        {
            _tokens = tokens;
            _lexer = lexer;
        }

        private Token Peek(int off = 0)
        {
            int i = _idx + off;
            return i < _tokens.Count ? _tokens[i] : _tokens[_tokens.Count - 1];
        }

        private Token Advance() => _tokens[_idx < _tokens.Count ? _idx++ : _tokens.Count - 1];

        private bool Check(TokKind k) => Peek().Kind == k;

        private bool Match(TokKind k)
        {
            if (Check(k)) { Advance(); return true; }
            return false;
        }

        private Token Expect(TokKind k, string expectedDesc)
        {
            var t = Peek();
            if (t.Kind == k) return Advance();
            throw new CadScriptException($"Ожидалось {expectedDesc}, но встречено '{t.Text}'", t.Line, t.Col, _lexer.GetSourceLine(t.Line));
        }

        private void ConsumeOptionalSemi()
        {
            Match(TokKind.Semi);
        }

        public List<Stmt> ParseProgram()
        {
            var stmts = new List<Stmt>();
            while (!Check(TokKind.Eof))
            {
                if (Match(TokKind.Semi)) continue;
                stmts.Add(ParseStatement());
            }
            return stmts;
        }

        private Stmt ParseStatement()
        {
            var t = Peek();
            switch (t.Kind)
            {
                case TokKind.LBrace: return ParseBlock();
                case TokKind.KwLet:
                case TokKind.KwConst:
                case TokKind.KwVar: return ParseVarDecl(consumeSemi: true);
                case TokKind.KwFunction: return ParseFuncDecl();
                case TokKind.KwIf: return ParseIf();
                case TokKind.KwWhile: return ParseWhile();
                case TokKind.KwDo: return ParseDoWhile();
                case TokKind.KwSwitch: return ParseSwitch();
                case TokKind.KwFor: return ParseFor();
                case TokKind.KwReturn:
                {
                    Advance();
                    Expr val = null;
                    if (!Check(TokKind.Semi) && !Check(TokKind.RBrace) && !Check(TokKind.Eof) && !Peek().PrecededByNewline)
                        val = ParseExpr();
                    ConsumeOptionalSemi();
                    return new ReturnStmt { Line = t.Line, Value = val };
                }
                case TokKind.KwBreak:
                    Advance(); ConsumeOptionalSemi(); return new BreakStmt { Line = t.Line };
                case TokKind.KwContinue:
                    Advance(); ConsumeOptionalSemi(); return new ContinueStmt { Line = t.Line };
                case TokKind.KwTry: return ParseTry();
                case TokKind.KwThrow:
                {
                    Advance();
                    Expr val = (!Check(TokKind.Semi) && !Check(TokKind.RBrace) && !Check(TokKind.Eof)) ? ParseExpr() : null;
                    ConsumeOptionalSemi();
                    return new ThrowStmt { Line = t.Line, Value = val };
                }
                default:
                {
                    var expr = ParseExpr();
                    ConsumeOptionalSemi();
                    return new ExprStmt { Line = t.Line, Expr = expr };
                }
            }
        }

        private TryStmt ParseTry()
        {
            var kw = Expect(TokKind.KwTry, "'try'");
            var tryBlk = ParseBlock();
            string catchVar = null;
            BlockStmt catchBlk = null;
            BlockStmt finallyBlk = null;

            if (Match(TokKind.KwCatch))
            {
                if (Match(TokKind.LParen))
                {
                    catchVar = Expect(TokKind.Ident, "имя переменной ошибки").Text;
                    Expect(TokKind.RParen, "')'");
                }
                catchBlk = ParseBlock();
            }
            if (Match(TokKind.KwFinally))
            {
                finallyBlk = ParseBlock();
            }
            if (catchBlk == null && finallyBlk == null)
                throw new CadScriptException("После блока try ожидается catch или finally", kw.Line, kw.Col, _lexer.GetSourceLine(kw.Line));

            return new TryStmt
            {
                Line = kw.Line,
                TryBlock = tryBlk,
                CatchVar = catchVar,
                CatchBlock = catchBlk,
                FinallyBlock = finallyBlk
            };
        }

        private BlockStmt ParseBlock()
        {
            var open = Expect(TokKind.LBrace, "'{'");
            var blk = new BlockStmt { Line = open.Line };
            while (!Check(TokKind.RBrace) && !Check(TokKind.Eof))
            {
                if (Match(TokKind.Semi)) continue;
                blk.Stmts.Add(ParseStatement());
            }
            Expect(TokKind.RBrace, "'}'");
            return blk;
        }

        private DestructPattern ParseDestructPattern()
        {
            if (Match(TokKind.LBracket))
            {
                var ap = new ArrayPattern();
                while (!Check(TokKind.RBracket) && !Check(TokKind.Eof))
                {
                    if (Match(TokKind.Comma))
                    {
                        ap.Elements.Add(new ArrayPatternElem { Pattern = null });
                        continue;
                    }
                    bool isRest = Match(TokKind.Spread);
                    var pat = ParseDestructPattern();
                    Expr def = (!isRest && Match(TokKind.Eq)) ? ParseAssignment() : null;
                    ap.Elements.Add(new ArrayPatternElem { Pattern = pat, DefaultExpr = def, IsRest = isRest });
                    if (isRest) break;
                    if (!Match(TokKind.Comma)) break;
                }
                Expect(TokKind.RBracket, "']'");
                return ap;
            }
            if (Match(TokKind.LBrace))
            {
                var op = new ObjPattern();
                while (!Check(TokKind.RBrace) && !Check(TokKind.Eof))
                {
                    if (Match(TokKind.Spread))
                    {
                        string restName = Expect(TokKind.Ident, "имя переменной").Text;
                        op.Props.Add(new ObjPatternProp { Key = restName, Target = new IdentPattern { Name = restName }, IsRest = true });
                        break;
                    }
                    var keyTok = Peek();
                    string key;
                    if (keyTok.Kind == TokKind.String) { key = Advance().Text; }
                    else { key = Expect(TokKind.Ident, "имя свойства").Text; }
                    DestructPattern target;
                    if (Match(TokKind.Colon))
                        target = ParseDestructPattern();
                    else
                        target = new IdentPattern { Name = key };
                    Expr def = Match(TokKind.Eq) ? ParseAssignment() : null;
                    op.Props.Add(new ObjPatternProp { Key = key, Target = target, DefaultExpr = def });
                    if (!Match(TokKind.Comma)) break;
                }
                Expect(TokKind.RBrace, "'}'");
                return op;
            }
            return new IdentPattern { Name = Expect(TokKind.Ident, "имя переменной").Text };
        }

        private Stmt ParseVarDecl(bool consumeSemi)
        {
            var kw = Advance(); // let / const / var
            var decls = new List<VarDeclStmt>();
            do
            {
                var d = new VarDeclStmt { Line = kw.Line };
                if (Check(TokKind.LBracket) || Check(TokKind.LBrace))
                {
                    d.Pattern = ParseDestructPattern();
                }
                else
                {
                    d.Name = Expect(TokKind.Ident, "имя переменной").Text;
                }

                if (Match(TokKind.Eq))
                    d.Init = ParseExpr();
                decls.Add(d);
            } while (Match(TokKind.Comma));

            if (consumeSemi) ConsumeOptionalSemi();
            if (decls.Count == 1) return decls[0];
            return new MultiVarDeclStmt { Line = kw.Line, Decls = decls };
        }

        private FuncDeclStmt ParseFuncDecl()
        {
            var kw = Expect(TokKind.KwFunction, "'function'");
            string name = Expect(TokKind.Ident, "имя функции").Text;
            var ps = ParseParamList();
            var body = ParseBlock().Stmts;
            return new FuncDeclStmt { Line = kw.Line, Name = name, Params = ps, Body = body };
        }

        private List<ParamSpec> ParseParamList()
        {
            var ps = new List<ParamSpec>();
            Expect(TokKind.LParen, "'('");
            if (!Check(TokKind.RParen))
            {
                do
                {
                    string pname = Expect(TokKind.Ident, "имя параметра").Text;
                    Expr def = Match(TokKind.Eq) ? ParseExpr() : null;
                    ps.Add(new ParamSpec { Name = pname, DefaultExpr = def });
                } while (Match(TokKind.Comma) && !Check(TokKind.RParen));
            }
            Expect(TokKind.RParen, "')'");
            return ps;
        }

        private IfStmt ParseIf()
        {
            var kw = Advance();
            Expect(TokKind.LParen, "'('");
            var cond = ParseExpr();
            Expect(TokKind.RParen, "')'");
            var thenS = ParseStatement();
            Stmt elseS = Match(TokKind.KwElse) ? ParseStatement() : null;
            return new IfStmt { Line = kw.Line, Cond = cond, Then = thenS, Else = elseS };
        }

        private WhileStmt ParseWhile()
        {
            var kw = Advance();
            Expect(TokKind.LParen, "'('");
            var cond = ParseExpr();
            Expect(TokKind.RParen, "')'");
            var body = ParseStatement();
            return new WhileStmt { Line = kw.Line, Cond = cond, Body = body };
        }

        private DoWhileStmt ParseDoWhile()
        {
            var kw = Advance(); // 'do'
            var body = ParseStatement();
            Expect(TokKind.KwWhile, "'while'");
            Expect(TokKind.LParen, "'('");
            var cond = ParseExpr();
            Expect(TokKind.RParen, "')'");
            ConsumeOptionalSemi();
            return new DoWhileStmt { Line = kw.Line, Body = body, Cond = cond };
        }

        private SwitchStmt ParseSwitch()
        {
            var kw = Advance(); // 'switch'
            Expect(TokKind.LParen, "'('");
            var disc = ParseExpr();
            Expect(TokKind.RParen, "')'");
            Expect(TokKind.LBrace, "'{'");
            var sw = new SwitchStmt { Line = kw.Line, Discriminant = disc };
            while (!Check(TokKind.RBrace) && !Check(TokKind.Eof))
            {
                SwitchCase sc = new SwitchCase();
                if (Match(TokKind.KwCase))
                {
                    sc.Test = ParseExpr();
                    Expect(TokKind.Colon, "':'");
                }
                else if (Match(TokKind.KwDefault))
                {
                    sc.Test = null;
                    Expect(TokKind.Colon, "':'");
                }
                else
                {
                    throw new CadScriptException($"Ожидалось 'case' или 'default' внутри switch", Peek().Line, Peek().Col, null);
                }
                while (!Check(TokKind.KwCase) && !Check(TokKind.KwDefault) && !Check(TokKind.RBrace) && !Check(TokKind.Eof))
                {
                    if (Match(TokKind.Semi)) continue;
                    sc.Stmts.Add(ParseStatement());
                }
                sw.Cases.Add(sc);
            }
            Expect(TokKind.RBrace, "'}'");
            return sw;
        }

        private Stmt ParseFor()
        {
            var kw = Advance();
            Expect(TokKind.LParen, "'('");

            // Check for `for (const x of arr)` / `for (const [a,b] of pts)` / `for (const {x,y} of objs)` / `for (let k in obj)`
            int save = _idx;
            bool hasDecl = Match(TokKind.KwLet) || Match(TokKind.KwConst) || Match(TokKind.KwVar);
            if (Check(TokKind.Ident) && (Peek(1).Kind == TokKind.KwOf || Peek(1).Kind == TokKind.KwIn))
            {
                string varName = Advance().Text;
                bool isIn = Advance().Kind == TokKind.KwIn;
                var iter = ParseExpr();
                Expect(TokKind.RParen, "')'");
                var body = ParseStatement();
                return new ForOfStmt { Line = kw.Line, VarName = varName, IsForIn = isIn, Iterable = iter, Body = body };
            }
            if (Check(TokKind.LBracket) || Check(TokKind.LBrace))
            {
                try
                {
                    var pat = ParseDestructPattern();
                    if (Check(TokKind.KwOf) || Check(TokKind.KwIn))
                    {
                        bool isIn = Advance().Kind == TokKind.KwIn;
                        var iter = ParseExpr();
                        Expect(TokKind.RParen, "')'");
                        var body = ParseStatement();
                        return new ForOfStmt { Line = kw.Line, Pattern = pat, IsForIn = isIn, Iterable = iter, Body = body };
                    }
                }
                catch (CadScriptException) { }
            }
            // Restore for standard C-style for(init; cond; update)
            _idx = save;

            Stmt init = null;
            if (!Check(TokKind.Semi))
            {
                if (Check(TokKind.KwLet) || Check(TokKind.KwConst) || Check(TokKind.KwVar))
                    init = ParseVarDecl(consumeSemi: false);
                else
                    init = new ExprStmt { Line = Peek().Line, Expr = ParseExpr() };
            }
            Expect(TokKind.Semi, "';'");
            Expr cond = !Check(TokKind.Semi) ? ParseExpr() : null;
            Expect(TokKind.Semi, "';'");
            Expr upd = !Check(TokKind.RParen) ? ParseExpr() : null;
            Expect(TokKind.RParen, "')'");
            var fBody = ParseStatement();
            return new ForStmt { Line = kw.Line, Init = init, Cond = cond, Update = upd, Body = fBody };
        }

        // ---- Expression Grammar ----

        public Expr ParseExpr() => ParseAssignment();

        private Expr ParseAssignment()
        {
            // Arrow function check: `ident => ...` or `(params) => ...`
            if (Check(TokKind.Ident) && Peek(1).Kind == TokKind.Arrow)
            {
                var id = Advance();
                Advance(); // =>
                return ParseArrowBody(id.Line, new List<ParamSpec> { new ParamSpec { Name = id.Text } });
            }
            if (Check(TokKind.LParen) && IsArrowParamListAhead())
            {
                int line = Peek().Line;
                var ps = ParseParamList();
                Expect(TokKind.Arrow, "'=>'");
                return ParseArrowBody(line, ps);
            }

            var left = ParseTernary();
            var t = Peek();
            if (t.Kind == TokKind.Eq || t.Kind == TokKind.PlusEq || t.Kind == TokKind.MinusEq ||
                t.Kind == TokKind.StarEq || t.Kind == TokKind.SlashEq || t.Kind == TokKind.PercentEq)
            {
                Advance();
                var right = ParseAssignment();
                return new AssignExpr { Line = t.Line, Op = t.Kind, Target = left, Value = right };
            }
            return left;
        }

        private bool IsArrowParamListAhead()
        {
            int save = _idx;
            try
            {
                if (!Match(TokKind.LParen)) return false;
                if (Match(TokKind.RParen)) return Check(TokKind.Arrow);
                while (true)
                {
                    if (!Match(TokKind.Ident)) return false;
                    if (Match(TokKind.Eq))
                    {
                        // Skip simple default token(s) up to ',' or ')'
                        int depth = 0;
                        while (!Check(TokKind.Eof))
                        {
                            var k = Peek().Kind;
                            if (depth == 0 && (k == TokKind.Comma || k == TokKind.RParen)) break;
                            if (k == TokKind.LParen || k == TokKind.LBracket || k == TokKind.LBrace) depth++;
                            else if (k == TokKind.RParen || k == TokKind.RBracket || k == TokKind.RBrace) depth--;
                            Advance();
                        }
                    }
                    if (Match(TokKind.Comma)) continue;
                    break;
                }
                return Match(TokKind.RParen) && Check(TokKind.Arrow);
            }
            finally
            {
                _idx = save;
            }
        }

        private FuncExpr ParseArrowBody(int line, List<ParamSpec> ps)
        {
            if (Check(TokKind.LBrace))
                return new FuncExpr { Line = line, Params = ps, Body = ParseBlock().Stmts };
            return new FuncExpr { Line = line, Params = ps, ExprBody = ParseAssignment() };
        }

        private Expr ParseTernary()
        {
            var cond = ParseNullish();
            if (Match(TokKind.Question))
            {
                var thenE = ParseAssignment();
                Expect(TokKind.Colon, "':'");
                var elseE = ParseAssignment();
                return new TernaryExpr { Line = cond.Line, Cond = cond, Then = thenE, Else = elseE };
            }
            return cond;
        }

        private Expr ParseNullish()
        {
            var left = ParseOr();
            while (Check(TokKind.QuestionQuestion))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseOr() };
            }
            return left;
        }

        private Expr ParseOr()
        {
            var left = ParseAnd();
            while (Check(TokKind.OrOr))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseAnd() };
            }
            return left;
        }

        private Expr ParseAnd()
        {
            var left = ParseBitOr();
            while (Check(TokKind.AndAnd))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseBitOr() };
            }
            return left;
        }

        private Expr ParseBitOr()
        {
            var left = ParseBitXor();
            while (Check(TokKind.Pipe))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseBitXor() };
            }
            return left;
        }

        private Expr ParseBitXor()
        {
            var left = ParseBitAnd();
            while (Check(TokKind.Caret))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseBitAnd() };
            }
            return left;
        }

        private Expr ParseBitAnd()
        {
            var left = ParseEquality();
            while (Check(TokKind.Amp))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseEquality() };
            }
            return left;
        }

        private Expr ParseEquality()
        {
            var left = ParseRelational();
            while (Check(TokKind.EqEq) || Check(TokKind.EqEqEq) || Check(TokKind.BangEq) || Check(TokKind.BangEqEq))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseRelational() };
            }
            return left;
        }

        private Expr ParseRelational()
        {
            var left = ParseShift();
            while (Check(TokKind.Lt) || Check(TokKind.LtEq) || Check(TokKind.Gt) || Check(TokKind.GtEq))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseShift() };
            }
            return left;
        }

        private Expr ParseShift()
        {
            var left = ParseAdditive();
            while (Check(TokKind.Shl) || Check(TokKind.Shr) || Check(TokKind.UShr))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseAdditive() };
            }
            return left;
        }

        private Expr ParseAdditive()
        {
            var left = ParseMultiplicative();
            while (Check(TokKind.Plus) || Check(TokKind.Minus))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseMultiplicative() };
            }
            return left;
        }

        private Expr ParseMultiplicative()
        {
            var left = ParseExponent();
            while (Check(TokKind.Star) || Check(TokKind.Slash) || Check(TokKind.Percent))
            {
                var op = Advance();
                left = new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseExponent() };
            }
            return left;
        }

        private Expr ParseExponent()
        {
            var left = ParseUnary();
            if (Check(TokKind.StarStar))
            {
                var op = Advance();
                return new BinaryExpr { Line = op.Line, Op = op.Kind, Left = left, Right = ParseExponent() };
            }
            return left;
        }

        private Expr ParseUnary()
        {
            var t = Peek();
            if (t.Kind == TokKind.Minus || t.Kind == TokKind.Plus || t.Kind == TokKind.Bang || t.Kind == TokKind.Tilde || t.Kind == TokKind.KwTypeof)
            {
                Advance();
                return new UnaryExpr { Line = t.Line, Op = t.Kind, Operand = ParseUnary() };
            }
            if (t.Kind == TokKind.PlusPlus || t.Kind == TokKind.MinusMinus)
            {
                Advance();
                return new UpdateExpr { Line = t.Line, Op = t.Kind, Target = ParseUnary(), Prefix = true };
            }
            if (t.Kind == TokKind.KwNew)
            {
                Advance(); // ignore `new` gracefully (e.g. `new Array(5)`)
                return ParsePostfix();
            }
            return ParsePostfix();
        }

        private Expr ParsePostfix()
        {
            var expr = ParsePrimary();
            bool hasOptional = false;
            while (true)
            {
                if (Match(TokKind.QuestionDot))
                {
                    hasOptional = true;
                    if (Match(TokKind.LBracket))
                    {
                        int ln = Peek().Line;
                        var idx = ParseExpr();
                        Expect(TokKind.RBracket, "']'");
                        expr = new IndexExpr { Line = ln, Obj = expr, Index = idx, Optional = true };
                    }
                    else if (Match(TokKind.LParen))
                    {
                        var call = new CallExpr { Line = expr.Line, Callee = expr, Optional = true };
                        if (!Check(TokKind.RParen))
                        {
                            do
                            {
                                bool sp = Match(TokKind.Spread);
                                call.Args.Add(ParseExpr());
                                call.IsSpread.Add(sp);
                            } while (Match(TokKind.Comma) && !Check(TokKind.RParen));
                        }
                        Expect(TokKind.RParen, "')'");
                        expr = call;
                    }
                    else
                    {
                        var prop = Advance();
                        expr = new MemberExpr { Line = prop.Line, Obj = expr, Prop = prop.Text, Optional = true };
                    }
                }
                else if (Match(TokKind.Dot))
                {
                    var prop = Advance(); // allow keywords as property names too (e.g. obj.of)
                    expr = new MemberExpr { Line = prop.Line, Obj = expr, Prop = prop.Text };
                }
                else if (Match(TokKind.LBracket))
                {
                    int ln = Peek().Line;
                    var idx = ParseExpr();
                    Expect(TokKind.RBracket, "']'");
                    expr = new IndexExpr { Line = ln, Obj = expr, Index = idx };
                }
                else if (Match(TokKind.LParen))
                {
                    var call = new CallExpr { Line = expr.Line, Callee = expr };
                    if (!Check(TokKind.RParen))
                    {
                        do
                        {
                            bool sp = Match(TokKind.Spread);
                            call.Args.Add(ParseExpr());
                            call.IsSpread.Add(sp);
                        } while (Match(TokKind.Comma) && !Check(TokKind.RParen));
                    }
                    Expect(TokKind.RParen, "')'");
                    expr = call;
                }
                else if (!Peek().PrecededByNewline && (Check(TokKind.PlusPlus) || Check(TokKind.MinusMinus)))
                {
                    var op = Advance();
                    expr = new UpdateExpr { Line = op.Line, Op = op.Kind, Target = expr, Prefix = false };
                }
                else
                {
                    break;
                }
            }
            return hasOptional ? (Expr)new OptionalChainExpr { Line = expr.Line, Inner = expr } : expr;
        }

        private Expr ParsePrimary()
        {
            var t = Peek();
            switch (t.Kind)
            {
                case TokKind.Number: Advance(); return new LiteralExpr { Line = t.Line, Value = t.NumValue };
                case TokKind.String: Advance(); return new LiteralExpr { Line = t.Line, Value = t.Text };
                case TokKind.KwTrue: Advance(); return new LiteralExpr { Line = t.Line, Value = true };
                case TokKind.KwFalse: Advance(); return new LiteralExpr { Line = t.Line, Value = false };
                case TokKind.KwNull:
                case TokKind.KwUndefined: Advance(); return new LiteralExpr { Line = t.Line, Value = null };
                case TokKind.Ident: Advance(); return new IdentExpr { Line = t.Line, Name = t.Text };
                case TokKind.Template:
                    Advance();
                    return ParseTemplateParts(t.Text, t.Line);
                case TokKind.LParen:
                {
                    Advance();
                    var inner = ParseExpr();
                    Expect(TokKind.RParen, "')'");
                    return inner;
                }
                case TokKind.LBracket:
                {
                    Advance();
                    var arr = new ArrayExpr { Line = t.Line };
                    if (!Check(TokKind.RBracket))
                    {
                        do
                        {
                            if (Check(TokKind.RBracket)) break; // trailing comma
                            bool sp = Match(TokKind.Spread);
                            arr.Elements.Add(ParseExpr());
                            arr.IsSpread.Add(sp);
                        } while (Match(TokKind.Comma));
                    }
                    Expect(TokKind.RBracket, "']'");
                    return arr;
                }
                case TokKind.LBrace:
                {
                    Advance();
                    var obj = new ObjectExpr { Line = t.Line };
                    if (!Check(TokKind.RBrace))
                    {
                        do
                        {
                            if (Check(TokKind.RBrace)) break; // trailing comma
                            var kt = Advance();
                            string key = kt.Text;
                            Expr val;
                            if (Match(TokKind.Colon))
                                val = ParseExpr();
                            else
                                val = new IdentExpr { Line = kt.Line, Name = key }; // shorthand { x, y }
                            obj.Props.Add(new KeyValuePair<string, Expr>(key, val));
                        } while (Match(TokKind.Comma));
                    }
                    Expect(TokKind.RBrace, "'}'");
                    return obj;
                }
                case TokKind.KwFunction:
                {
                    Advance();
                    string fnName = Check(TokKind.Ident) ? Advance().Text : null;
                    var ps = ParseParamList();
                    var body = ParseBlock().Stmts;
                    return new FuncExpr { Line = t.Line, Name = fnName, Params = ps, Body = body };
                }
                default:
                    throw new CadScriptException($"Неожиданный токен '{t.Text}'", t.Line, t.Col, _lexer.GetSourceLine(t.Line));
            }
        }

        private TemplateExpr ParseTemplateParts(string raw, int line)
        {
            var res = new TemplateExpr { Line = line };
            var lit = new StringBuilder();
            int i = 0;
            while (i < raw.Length)
            {
                if (raw[i] == '\\' && i + 1 < raw.Length)
                {
                    char esc = raw[i + 1];
                    if (esc == 'n') lit.Append('\n');
                    else if (esc == 't') lit.Append('\t');
                    else lit.Append(esc);
                    i += 2;
                    continue;
                }
                if (raw[i] == '$' && i + 1 < raw.Length && raw[i + 1] == '{')
                {
                    if (lit.Length > 0)
                    {
                        res.Parts.Add(new LiteralExpr { Line = line, Value = lit.ToString() });
                        lit.Clear();
                    }
                    i += 2;
                    int start = i;
                    int depth = 1;
                    while (i < raw.Length && depth > 0)
                    {
                        if (raw[i] == '{') depth++;
                        else if (raw[i] == '}') depth--;
                        if (depth > 0) i++;
                    }
                    string exprSrc = raw.Substring(start, i - start);
                    if (i < raw.Length && raw[i] == '}') i++;
                    var subLex = new CadScriptLexer(exprSrc);
                    var subParser = new CadScriptParser(subLex.Tokenize(), subLex);
                    res.Parts.Add(subParser.ParseExpr());
                    continue;
                }
                lit.Append(raw[i++]);
            }
            if (lit.Length > 0 || res.Parts.Count == 0)
                res.Parts.Add(new LiteralExpr { Line = line, Value = lit.ToString() });
            return res;
        }
    }

    // ========================== SANDBOXED EVALUATOR ==========================

    internal sealed class CadScriptEvaluator
    {
        private sealed class ReturnSignal : Exception { public object Value; }
        private sealed class BreakSignal : Exception { }
        private sealed class ContinueSignal : Exception { }
        private sealed class ScriptThrowSignal : Exception
        {
            public object Value;
            public int Line;
        }

        private readonly CadScriptLexer _lexer;
        private readonly Stopwatch _sw = new Stopwatch();
        public int MaxOps { get; set; } = 300000;
        public int MaxCallDepth { get; set; } = 64;
        public int TimeoutMs { get; set; } = 3000;

        public int OpsExecuted { get; private set; }
        public long ElapsedMs => _sw.ElapsedMilliseconds;

        private int _callDepth;

        public CadScriptEvaluator(CadScriptLexer lexer)
        {
            _lexer = lexer;
        }

        private void Tick(int line)
        {
            OpsExecuted++;
            if (OpsExecuted > MaxOps)
                throw new CadScriptException($"Превышен лимит инструкций песочницы ({MaxOps} операций — проверьте бесконечный цикл!)", line, 0, _lexer.GetSourceLine(line), isSandboxLimit: true);
            if ((OpsExecuted & 255) == 0 && _sw.ElapsedMilliseconds > TimeoutMs)
                throw new CadScriptException($"Превышен таймаут выполнения скрипта ({TimeoutMs} мс)", line, 0, _lexer.GetSourceLine(line), isSandboxLimit: true);
        }

        public void Execute(List<Stmt> program, ScriptEnv globalEnv)
        {
            _sw.Restart();
            // Hoist top-level function declarations so helper functions can appear anywhere
            foreach (var st in program)
            {
                if (st is FuncDeclStmt fd)
                {
                    globalEnv.Define(fd.Name, new ScriptClosure
                    {
                        Name = fd.Name,
                        Params = fd.Params,
                        Body = fd.Body,
                        ClosureEnv = globalEnv
                    });
                }
            }
            try
            {
                foreach (var st in program)
                {
                    if (st is FuncDeclStmt) continue;
                    ExecStmt(st, globalEnv);
                }
            }
            catch (ScriptThrowSignal th)
            {
                throw new CadScriptException(ToScriptString(th.Value), th.Line, 0, _lexer.GetSourceLine(th.Line));
            }
            _sw.Stop();
        }

        public object InvokeCallback(object callable, List<object> args, int line = 0)
        {
            string outer = StrictCall;
            StrictCall = null; // the callback is script code again
            try { return CallValue(callable, args ?? new List<object>(), line); }
            finally { StrictCall = outer; }
        }

        private void ExecStmt(Stmt st, ScriptEnv env)
        {
            Tick(st.Line);
            if (st is BlockStmt blk)
            {
                var child = new ScriptEnv(env);
                foreach (var s in blk.Stmts) ExecStmt(s, child);
            }
            else if (st is ExprStmt es)
            {
                EvalExpr(es.Expr, env);
            }
            else if (st is VarDeclStmt vd)
            {
                ExecVarDecl(vd, env);
            }
            else if (st is MultiVarDeclStmt mvd)
            {
                foreach (var d in mvd.Decls) ExecVarDecl(d, env);
            }
            else if (st is FuncDeclStmt fd)
            {
                env.Define(fd.Name, new ScriptClosure
                {
                    Name = fd.Name,
                    Params = fd.Params,
                    Body = fd.Body,
                    ClosureEnv = env
                });
            }
            else if (st is IfStmt ifs)
            {
                if (IsTruthy(EvalExpr(ifs.Cond, env))) ExecStmt(ifs.Then, env);
                else if (ifs.Else != null) ExecStmt(ifs.Else, env);
            }
            else if (st is WhileStmt ws)
            {
                while (IsTruthy(EvalExpr(ws.Cond, env)))
                {
                    Tick(ws.Line);
                    try { ExecStmt(ws.Body, env); }
                    catch (BreakSignal) { break; }
                    catch (ContinueSignal) { continue; }
                }
            }
            else if (st is DoWhileStmt dw)
            {
                do
                {
                    Tick(dw.Line);
                    try { ExecStmt(dw.Body, env); }
                    catch (BreakSignal) { break; }
                    catch (ContinueSignal) { }
                } while (IsTruthy(EvalExpr(dw.Cond, env)));
            }
            else if (st is SwitchStmt sw)
            {
                object disc = EvalExpr(sw.Discriminant, env);
                int matchIdx = -1;
                int defaultIdx = -1;
                for (int i = 0; i < sw.Cases.Count; i++)
                {
                    var sc = sw.Cases[i];
                    if (sc.Test == null)
                    {
                        if (defaultIdx < 0) defaultIdx = i;
                    }
                    else if (matchIdx < 0 && ValuesEqual(disc, EvalExpr(sc.Test, env)))
                    {
                        matchIdx = i;
                    }
                }
                int startIdx = matchIdx >= 0 ? matchIdx : defaultIdx;
                if (startIdx >= 0)
                {
                    var swEnv = new ScriptEnv(env);
                    bool broken = false;
                    for (int i = startIdx; i < sw.Cases.Count && !broken; i++)
                    {
                        foreach (var inner in sw.Cases[i].Stmts)
                        {
                            try { ExecStmt(inner, swEnv); }
                            catch (BreakSignal) { broken = true; break; }
                        }
                    }
                }
            }
            else if (st is ForStmt fs)
            {
                var loopEnv = new ScriptEnv(env);
                if (fs.Init != null) ExecStmt(fs.Init, loopEnv);
                while (fs.Cond == null || IsTruthy(EvalExpr(fs.Cond, loopEnv)))
                {
                    Tick(fs.Line);
                    try { ExecStmt(fs.Body, loopEnv); }
                    catch (BreakSignal) { break; }
                    catch (ContinueSignal) { }
                    if (fs.Update != null) EvalExpr(fs.Update, loopEnv);
                }
            }
            else if (st is ForOfStmt fo)
            {
                var iterVal = EvalExpr(fo.Iterable, env);
                IEnumerable<object> seq = null;
                if (fo.IsForIn && iterVal is Dictionary<string, object> dict)
                    seq = dict.Keys.Cast<object>().ToList();
                else if (iterVal is List<object> list)
                    seq = list.ToList();
                else if (iterVal is string str)
                    seq = str.Select(c => (object)c.ToString()).ToList();
                else if (iterVal is Dictionary<string, object> d2)
                    seq = d2.Keys.Cast<object>().ToList();

                if (seq != null)
                {
                    foreach (var item in seq)
                    {
                        Tick(fo.Line);
                        var iterEnv = new ScriptEnv(env);
                        if (fo.Pattern != null)
                            BindPattern(fo.Pattern, item, iterEnv);
                        else
                            iterEnv.Define(fo.VarName, item);
                        try { ExecStmt(fo.Body, iterEnv); }
                        catch (BreakSignal) { break; }
                        catch (ContinueSignal) { continue; }
                    }
                }
            }
            else if (st is ReturnStmt rs)
            {
                throw new ReturnSignal { Value = rs.Value != null ? EvalExpr(rs.Value, env) : null };
            }
            else if (st is BreakStmt) throw new BreakSignal();
            else if (st is ContinueStmt) throw new ContinueSignal();
            else if (st is ThrowStmt ths)
            {
                throw new ScriptThrowSignal { Value = ths.Value != null ? EvalExpr(ths.Value, env) : "Error", Line = ths.Line };
            }
            else if (st is TryStmt trs)
            {
                try
                {
                    ExecStmt(trs.TryBlock, env);
                }
                catch (ReturnSignal) { throw; }
                catch (BreakSignal) { throw; }
                catch (ContinueSignal) { throw; }
                catch (CadScriptException cse) when (cse.IsSandboxLimit) { throw; }
                catch (ScriptThrowSignal th) when (trs.CatchBlock != null)
                {
                    var catchEnv = new ScriptEnv(env);
                    if (!string.IsNullOrEmpty(trs.CatchVar))
                        catchEnv.Define(trs.CatchVar, th.Value);
                    ExecStmt(trs.CatchBlock, catchEnv);
                }
                catch (Exception ex) when (trs.CatchBlock != null)
                {
                    var catchEnv = new ScriptEnv(env);
                    if (!string.IsNullOrEmpty(trs.CatchVar))
                    {
                        catchEnv.Define(trs.CatchVar, new Dictionary<string, object>(StringComparer.Ordinal)
                        {
                            ["__error"] = true,
                            ["name"] = "Error",
                            ["message"] = ex.Message ?? "Error"
                        });
                    }
                    ExecStmt(trs.CatchBlock, catchEnv);
                }
                finally
                {
                    if (trs.FinallyBlock != null)
                        ExecStmt(trs.FinallyBlock, env);
                }
            }
        }

        private void BindPattern(DestructPattern pat, object val, ScriptEnv env)
        {
            if (pat == null) return;
            if (pat is IdentPattern ip)
            {
                if (!string.IsNullOrEmpty(ip.Name))
                    env.Define(ip.Name, val);
                return;
            }
            if (pat is ArrayPattern ap)
            {
                var arr = val as List<object>;
                for (int i = 0; i < ap.Elements.Count; i++)
                {
                    var el = ap.Elements[i];
                    if (el.Pattern == null) continue; // hole
                    if (el.IsRest)
                    {
                        var rest = (arr != null && i < arr.Count)
                            ? arr.GetRange(i, arr.Count - i)
                            : new List<object>();
                        BindPattern(el.Pattern, rest, env);
                        break;
                    }
                    object itemVal = (arr != null && i < arr.Count) ? arr[i] : null;
                    if (itemVal == null && el.DefaultExpr != null)
                        itemVal = EvalExpr(el.DefaultExpr, env);
                    BindPattern(el.Pattern, itemVal, env);
                }
                return;
            }
            if (pat is ObjPattern op)
            {
                var dict = val as Dictionary<string, object>;
                var usedKeys = new HashSet<string>(StringComparer.Ordinal);
                foreach (var prop in op.Props)
                {
                    if (prop.IsRest)
                    {
                        var rest = new Dictionary<string, object>(StringComparer.Ordinal);
                        if (dict != null)
                        {
                            foreach (var kv in dict)
                            {
                                if (!usedKeys.Contains(kv.Key))
                                    rest[kv.Key] = kv.Value;
                            }
                        }
                        BindPattern(prop.Target, rest, env);
                        break;
                    }
                    usedKeys.Add(prop.Key);
                    object propVal = null;
                    if (dict != null) dict.TryGetValue(prop.Key, out propVal);
                    if (propVal == null && prop.DefaultExpr != null)
                        propVal = EvalExpr(prop.DefaultExpr, env);
                    BindPattern(prop.Target, propVal, env);
                }
            }
        }

        private void ExecVarDecl(VarDeclStmt vd, ScriptEnv env)
        {
            object val = vd.Init != null ? EvalExpr(vd.Init, env) : null;
            if (vd.Pattern != null)
            {
                BindPattern(vd.Pattern, val, env);
            }
            else
            {
                env.Define(vd.Name, val);
            }
        }

        private object EvalExpr(Expr e, ScriptEnv env)
        {
            Tick(e.Line);
            if (e is LiteralExpr lit) return lit.Value;

            if (e is IdentExpr id)
            {
                object v;
                if (env.TryGet(id.Name, out v)) return v;
                throw new CadScriptException($"Неизвестная переменная или функция '{id.Name}'", e.Line, 0, _lexer.GetSourceLine(e.Line));
            }

            if (e is ArrayExpr arr)
            {
                var list = new List<object>(arr.Elements.Count);
                for (int i = 0; i < arr.Elements.Count; i++)
                {
                    object el = EvalExpr(arr.Elements[i], env);
                    if (arr.IsSpread[i] && el is List<object> sp) list.AddRange(sp);
                    else list.Add(el);
                }
                return list;
            }

            if (e is ObjectExpr obj)
            {
                var dict = new Dictionary<string, object>(StringComparer.Ordinal);
                foreach (var kv in obj.Props)
                    dict[kv.Key] = EvalExpr(kv.Value, env);
                return dict;
            }

            if (e is TemplateExpr tpl)
            {
                var sb = new StringBuilder();
                foreach (var part in tpl.Parts)
                    sb.Append(ToScriptString(EvalExpr(part, env)));
                return sb.ToString();
            }

            if (e is FuncExpr fe)
            {
                return new ScriptClosure
                {
                    Name = fe.Name,
                    Params = fe.Params,
                    Body = fe.Body,
                    ExprBody = fe.ExprBody,
                    ClosureEnv = env
                };
            }

            if (e is UnaryExpr ue)
            {
                object v = EvalExpr(ue.Operand, env);
                switch (ue.Op)
                {
                    case TokKind.Minus: return -ToNumber(v);
                    case TokKind.Plus: return ToNumber(v);
                    case TokKind.Bang: return !IsTruthy(v);
                    case TokKind.Tilde: return (double)(~ToInt32(v));
                    case TokKind.KwTypeof:
                        if (v == null) return "undefined";
                        if (v is bool) return "boolean";
                        if (v is double) return "number";
                        if (v is string) return "string";
                        if (v is ScriptClosure || v is NativeScriptFunc) return "function";
                        return "object";
                }
            }

            if (e is UpdateExpr up)
            {
                double cur = ToNumber(EvalExpr(up.Target, env));
                double next = up.Op == TokKind.PlusPlus ? cur + 1.0 : cur - 1.0;
                AssignTarget(up.Target, next, env);
                return up.Prefix ? next : cur;
            }

            if (e is AssignExpr ae)
            {
                object rhs = EvalExpr(ae.Value, env);
                object finalVal = rhs;
                if (ae.Op != TokKind.Eq)
                {
                    object cur = EvalExpr(ae.Target, env);
                    switch (ae.Op)
                    {
                        case TokKind.PlusEq:
                            finalVal = (cur is string || rhs is string)
                                ? (object)(ToScriptString(cur) + ToScriptString(rhs))
                                : (object)(ToNumber(cur) + ToNumber(rhs));
                            break;
                        case TokKind.MinusEq: finalVal = ToNumber(cur) - ToNumber(rhs); break;
                        case TokKind.StarEq: finalVal = ToNumber(cur) * ToNumber(rhs); break;
                        case TokKind.SlashEq: finalVal = ToNumber(cur) / ToNumber(rhs); break;
                        case TokKind.PercentEq: finalVal = ToNumber(cur) % ToNumber(rhs); break;
                    }
                }
                AssignTarget(ae.Target, finalVal, env);
                return finalVal;
            }

            if (e is TernaryExpr te)
                return IsTruthy(EvalExpr(te.Cond, env)) ? EvalExpr(te.Then, env) : EvalExpr(te.Else, env);

            if (e is OptionalChainExpr oce)
            {
                bool shortCircuited;
                return EvalChain(oce.Inner, env, out shortCircuited);
            }

            if (e is BinaryExpr be)
            {
                if (be.Op == TokKind.QuestionQuestion)
                {
                    object lv = EvalExpr(be.Left, env);
                    return lv != null ? lv : EvalExpr(be.Right, env);
                }
                if (be.Op == TokKind.AndAnd)
                {
                    object lv = EvalExpr(be.Left, env);
                    return IsTruthy(lv) ? EvalExpr(be.Right, env) : lv;
                }
                if (be.Op == TokKind.OrOr)
                {
                    object lv = EvalExpr(be.Left, env);
                    return IsTruthy(lv) ? lv : EvalExpr(be.Right, env);
                }

                object l = EvalExpr(be.Left, env);
                object r = EvalExpr(be.Right, env);
                switch (be.Op)
                {
                    case TokKind.Plus:
                        if (l is string || r is string)
                            return ToScriptString(l) + ToScriptString(r);
                        return ToNumber(l) + ToNumber(r);
                    case TokKind.Minus: return ToNumber(l) - ToNumber(r);
                    case TokKind.Star: return ToNumber(l) * ToNumber(r);
                    case TokKind.Slash: return ToNumber(l) / ToNumber(r);
                    case TokKind.Percent: return ToNumber(l) % ToNumber(r);
                    case TokKind.StarStar: return Math.Pow(ToNumber(l), ToNumber(r));
                    case TokKind.Amp: return (double)(ToInt32(l) & ToInt32(r));
                    case TokKind.Pipe: return (double)(ToInt32(l) | ToInt32(r));
                    case TokKind.Caret: return (double)(ToInt32(l) ^ ToInt32(r));
                    case TokKind.Shl: return (double)(ToInt32(l) << (ToInt32(r) & 31));
                    case TokKind.Shr: return (double)(ToInt32(l) >> (ToInt32(r) & 31));
                    case TokKind.UShr: return (double)(ToUInt32(l) >> (ToInt32(r) & 31));
                    case TokKind.Lt: return ToNumber(l) < ToNumber(r);
                    case TokKind.LtEq: return ToNumber(l) <= ToNumber(r);
                    case TokKind.Gt: return ToNumber(l) > ToNumber(r);
                    case TokKind.GtEq: return ToNumber(l) >= ToNumber(r);
                    case TokKind.EqEq:
                    case TokKind.EqEqEq: return ValuesEqual(l, r);
                    case TokKind.BangEq:
                    case TokKind.BangEqEq: return !ValuesEqual(l, r);
                }
            }

            if (e is MemberExpr me)
            {
                object target = EvalExpr(me.Obj, env);
                return GetMember(target, me.Prop, me.Line);
            }

            if (e is IndexExpr ie)
            {
                object target = EvalExpr(ie.Obj, env);
                object idx = EvalExpr(ie.Index, env);
                if (target is List<object> list)
                {
                    int i = (int)Math.Floor(ToNumber(idx));
                    if (i >= 0 && i < list.Count) return list[i];
                    return null;
                }
                if (target is Dictionary<string, object> dict)
                {
                    string key = ToScriptString(idx);
                    object val;
                    return dict.TryGetValue(key, out val) ? val : null;
                }
                if (target is string s)
                {
                    int i = (int)Math.Floor(ToNumber(idx));
                    return (i >= 0 && i < s.Length) ? s[i].ToString() : null;
                }
                return null;
            }

            if (e is CallExpr ce)
            {
                object callee = EvalExpr(ce.Callee, env);
                var args = new List<object>(ce.Args.Count);
                for (int i = 0; i < ce.Args.Count; i++)
                {
                    object a = EvalExpr(ce.Args[i], env);
                    if (ce.IsSpread[i] && a is List<object> sp) args.AddRange(sp);
                    else args.Add(a);
                }
                return CallValue(callee, args, ce.Line);
            }

            return null;
        }

        private object EvalChain(Expr e, ScriptEnv env, out bool shortCircuited)
        {
            shortCircuited = false;
            if (e is MemberExpr me)
            {
                bool sc;
                object target = EvalChain(me.Obj, env, out sc);
                if (sc || (me.Optional && target == null))
                {
                    shortCircuited = true;
                    return null;
                }
                return GetMember(target, me.Prop, me.Line);
            }
            if (e is IndexExpr ie)
            {
                bool sc;
                object target = EvalChain(ie.Obj, env, out sc);
                if (sc || (ie.Optional && target == null))
                {
                    shortCircuited = true;
                    return null;
                }
                object idx = EvalExpr(ie.Index, env);
                if (target is List<object> list)
                {
                    int i = (int)Math.Floor(ToNumber(idx));
                    return (i >= 0 && i < list.Count) ? list[i] : null;
                }
                if (target is Dictionary<string, object> dict)
                {
                    object val;
                    return dict.TryGetValue(ToScriptString(idx), out val) ? val : null;
                }
                if (target is string s)
                {
                    int i = (int)Math.Floor(ToNumber(idx));
                    return (i >= 0 && i < s.Length) ? s[i].ToString() : null;
                }
                return null;
            }
            if (e is CallExpr ce)
            {
                bool sc;
                object callee = EvalChain(ce.Callee, env, out sc);
                if (sc || (ce.Optional && callee == null))
                {
                    shortCircuited = true;
                    return null;
                }
                var args = new List<object>(ce.Args.Count);
                for (int i = 0; i < ce.Args.Count; i++)
                {
                    object a = EvalExpr(ce.Args[i], env);
                    if (ce.IsSpread[i] && a is List<object> sp) args.AddRange(sp);
                    else args.Add(a);
                }
                return CallValue(callee, args, ce.Line);
            }
            return EvalExpr(e, env);
        }

        private static int ToInt32(object v)
        {
            double d = ToNumber(v);
            if (double.IsNaN(d) || double.IsInfinity(d) || d == 0.0) return 0;
            double truncated = Math.Truncate(d) % 4294967296.0;
            if (truncated < 0) truncated += 4294967296.0;
            return unchecked((int)(uint)truncated);
        }

        private static uint ToUInt32(object v)
        {
            return unchecked((uint)ToInt32(v));
        }

        private void AssignTarget(Expr target, object value, ScriptEnv env)
        {
            if (target is IdentExpr id)
            {
                env.Assign(id.Name, value);
            }
            else if (target is MemberExpr me)
            {
                object obj = EvalExpr(me.Obj, env);
                if (obj is Dictionary<string, object> dict) dict[me.Prop] = value;
            }
            else if (target is IndexExpr ie)
            {
                object obj = EvalExpr(ie.Obj, env);
                object idx = EvalExpr(ie.Index, env);
                if (obj is List<object> list)
                {
                    int i = (int)Math.Floor(ToNumber(idx));
                    if (i >= 0)
                    {
                        while (list.Count <= i) list.Add(null);
                        list[i] = value;
                    }
                }
                else if (obj is Dictionary<string, object> dict)
                {
                    dict[ToScriptString(idx)] = value;
                }
            }
        }

        private object CallValue(object callee, List<object> args, int line)
        {
            if (callee is NativeScriptFunc nf)
            {
                try { return nf(args); }
                catch (CadScriptException ex) when (ex.Line <= 0 && line > 0)
                {
                    throw new CadScriptException(ex.Message, line, 0, _lexer.GetSourceLine(line), ex.IsSandboxLimit);
                }
                catch (CadScriptException) { throw; }
                catch (Exception ex)
                {
                    throw new CadScriptException($"Ошибка вызова встроенной функции: {ex.Message}", line, 0, _lexer.GetSourceLine(line));
                }
            }
            if (callee is ScriptClosure cl)
            {
                if (_callDepth >= MaxCallDepth)
                    throw new CadScriptException($"Превышена максимальная глубина стека вызовов ({MaxCallDepth})", line, 0, _lexer.GetSourceLine(line), isSandboxLimit: true);
                _callDepth++;
                try
                {
                    var callEnv = new ScriptEnv(cl.ClosureEnv);
                    for (int i = 0; i < cl.Params.Count; i++)
                    {
                        object pval = i < args.Count ? args[i] : (cl.Params[i].DefaultExpr != null ? EvalExpr(cl.Params[i].DefaultExpr, callEnv) : null);
                        callEnv.Define(cl.Params[i].Name, pval);
                    }
                    if (cl.ExprBody != null)
                        return EvalExpr(cl.ExprBody, callEnv);
                    try
                    {
                        foreach (var st in cl.Body) ExecStmt(st, callEnv);
                    }
                    catch (ReturnSignal ret)
                    {
                        return ret.Value;
                    }
                    return null;
                }
                finally
                {
                    _callDepth--;
                }
            }
            throw new CadScriptException("Попытка вызвать значение, не являющееся функцией", line, 0, _lexer.GetSourceLine(line));
        }

        private object GetMember(object obj, string prop, int line)
        {
            if (obj == null)
                throw new CadScriptException($"Нельзя прочитать свойство '{prop}' у null/undefined", line, 0, _lexer.GetSourceLine(line));

            if (obj is Dictionary<string, object> dict)
            {
                object v;
                if (dict.TryGetValue(prop, out v)) return v;
                return null;
            }

            if (obj is List<object> list)
            {
                switch (prop)
                {
                    case "length": return (double)list.Count;
                    case "push": return (NativeScriptFunc)(a => { foreach (var x in a) list.Add(x); return (double)list.Count; });
                    case "pop": return (NativeScriptFunc)(a => { if (list.Count == 0) return null; var last = list[list.Count - 1]; list.RemoveAt(list.Count - 1); return last; });
                    case "shift": return (NativeScriptFunc)(a => { if (list.Count == 0) return null; var first = list[0]; list.RemoveAt(0); return first; });
                    case "unshift": return (NativeScriptFunc)(a => { list.InsertRange(0, a); return (double)list.Count; });
                    case "reverse": return (NativeScriptFunc)(a => { list.Reverse(); return list; });
                    case "slice": return (NativeScriptFunc)(a =>
                    {
                        int s = a.Count > 0 ? (int)ToNumber(a[0]) : 0;
                        int e = a.Count > 1 ? (int)ToNumber(a[1]) : list.Count;
                        if (s < 0) s = Math.Max(0, list.Count + s);
                        if (e < 0) e = Math.Max(0, list.Count + e);
                        s = Math.Min(s, list.Count); e = Math.Min(e, list.Count);
                        return e > s ? list.GetRange(s, e - s) : new List<object>();
                    });
                    case "concat": return (NativeScriptFunc)(a =>
                    {
                        var res = new List<object>(list);
                        foreach (var x in a)
                        {
                            if (x is List<object> sub) res.AddRange(sub);
                            else res.Add(x);
                        }
                        return res;
                    });
                    case "join": return (NativeScriptFunc)(a =>
                    {
                        string sep = a.Count > 0 ? ToScriptString(a[0]) : ",";
                        return string.Join(sep, list.Select(ToScriptString));
                    });
                    case "map": return (NativeScriptFunc)(a =>
                    {
                        var res = new List<object>(list.Count);
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            res.Add(CallValue(fn, new List<object> { list[i], (double)i }, line));
                        return res;
                    });
                    case "filter": return (NativeScriptFunc)(a =>
                    {
                        var res = new List<object>();
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            if (IsTruthy(CallValue(fn, new List<object> { list[i], (double)i }, line)))
                                res.Add(list[i]);
                        return res;
                    });
                    case "forEach": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            CallValue(fn, new List<object> { list[i], (double)i }, line);
                        return null;
                    });
                    case "reduce": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        int startIdx = a.Count > 1 ? 0 : 1;
                        object acc = a.Count > 1 ? a[1] : (list.Count > 0 ? list[0] : null);
                        for (int i = startIdx; i < list.Count; i++)
                            acc = CallValue(fn, new List<object> { acc, list[i], (double)i }, line);
                        return acc;
                    });
                    case "includes": return (NativeScriptFunc)(a => a.Count > 0 && list.Any(x => ValuesEqual(x, a[0])));
                    case "indexOf": return (NativeScriptFunc)(a =>
                    {
                        if (a.Count == 0) return -1.0;
                        for (int i = 0; i < list.Count; i++) if (ValuesEqual(list[i], a[0])) return (double)i;
                        return -1.0;
                    });
                    case "sort": return (NativeScriptFunc)(a =>
                    {
                        object cmpFn = a.Count > 0 ? a[0] : null;
                        // Stable merge/insertion sort (avoids .NET List.Sort exception if LLM comparator isn't strictly transitive!)
                        int n = list.Count;
                        for (int i = 1; i < n; i++)
                        {
                            object cur = list[i];
                            int j = i - 1;
                            while (j >= 0)
                            {
                                Tick(line);
                                double cmp = cmpFn != null
                                    ? ToNumber(CallValue(cmpFn, new List<object> { list[j], cur }, line))
                                    : string.CompareOrdinal(ToScriptString(list[j]), ToScriptString(cur));
                                if (cmp > 0.0)
                                {
                                    list[j + 1] = list[j];
                                    j--;
                                }
                                else break;
                            }
                            list[j + 1] = cur;
                        }
                        return list;
                    });
                    case "find": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            if (IsTruthy(CallValue(fn, new List<object> { list[i], (double)i }, line)))
                                return list[i];
                        return null;
                    });
                    case "findIndex": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            if (IsTruthy(CallValue(fn, new List<object> { list[i], (double)i }, line)))
                                return (double)i;
                        return -1.0;
                    });
                    case "some": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            if (IsTruthy(CallValue(fn, new List<object> { list[i], (double)i }, line)))
                                return true;
                        return false;
                    });
                    case "every": return (NativeScriptFunc)(a =>
                    {
                        object fn = a.Count > 0 ? a[0] : null;
                        for (int i = 0; i < list.Count; i++)
                            if (!IsTruthy(CallValue(fn, new List<object> { list[i], (double)i }, line)))
                                return false;
                        return true;
                    });
                    case "splice": return (NativeScriptFunc)(a =>
                    {
                        int s = a.Count > 0 ? (int)ToNumber(a[0]) : 0;
                        if (s < 0) s = Math.Max(0, list.Count + s);
                        s = Math.Min(s, list.Count);
                        int del = a.Count > 1 ? Math.Max(0, Math.Min(list.Count - s, (int)ToNumber(a[1]))) : (list.Count - s);
                        var removed = list.GetRange(s, del);
                        list.RemoveRange(s, del);
                        if (a.Count > 2)
                            list.InsertRange(s, a.GetRange(2, a.Count - 2));
                        return removed;
                    });
                    case "flat": return (NativeScriptFunc)(a =>
                    {
                        var res = new List<object>();
                        foreach (var x in list)
                        {
                            if (x is List<object> sub) res.AddRange(sub);
                            else res.Add(x);
                        }
                        return res;
                    });
                }
                return null;
            }

            if (obj is string str)
            {
                switch (prop)
                {
                    case "length": return (double)str.Length;
                    case "toUpperCase": return (NativeScriptFunc)(a => str.ToUpperInvariant());
                    case "toLowerCase": return (NativeScriptFunc)(a => str.ToLowerInvariant());
                    case "trim": return (NativeScriptFunc)(a => str.Trim());
                    case "split": return (NativeScriptFunc)(a =>
                    {
                        string sep = a.Count > 0 ? ToScriptString(a[0]) : "";
                        var parts = string.IsNullOrEmpty(sep)
                            ? str.Select(c => (object)c.ToString()).ToList()
                            : str.Split(new[] { sep }, StringSplitOptions.None).Cast<object>().ToList();
                        return parts;
                    });
                    case "replace":
                    case "replaceAll": return (NativeScriptFunc)(a =>
                    {
                        if (a.Count < 2) return str;
                        string from = ToScriptString(a[0]);
                        string to = ToScriptString(a[1]);
                        return string.IsNullOrEmpty(from) ? str : str.Replace(from, to);
                    });
                    case "includes": return (NativeScriptFunc)(a => a.Count > 0 && str.Contains(ToScriptString(a[0])));
                    case "startsWith": return (NativeScriptFunc)(a => a.Count > 0 && str.StartsWith(ToScriptString(a[0]), StringComparison.Ordinal));
                    case "endsWith": return (NativeScriptFunc)(a => a.Count > 0 && str.EndsWith(ToScriptString(a[0]), StringComparison.Ordinal));
                    case "slice":
                    case "substring": return (NativeScriptFunc)(a =>
                    {
                        int s = a.Count > 0 ? (int)ToNumber(a[0]) : 0;
                        int e = a.Count > 1 ? (int)ToNumber(a[1]) : str.Length;
                        if (s < 0) s = Math.Max(0, str.Length + s);
                        if (e < 0) e = Math.Max(0, str.Length + e);
                        s = Math.Min(s, str.Length); e = Math.Min(e, str.Length);
                        return e > s ? str.Substring(s, e - s) : "";
                    });
                    case "padStart": return (NativeScriptFunc)(a =>
                    {
                        int n = a.Count > 0 ? (int)ToNumber(a[0]) : str.Length;
                        char ch = (a.Count > 1 && ToScriptString(a[1]).Length > 0) ? ToScriptString(a[1])[0] : ' ';
                        return str.PadLeft(n, ch);
                    });
                }
                return null;
            }

            if (obj is double num)
            {
                switch (prop)
                {
                    case "toFixed": return (NativeScriptFunc)(a =>
                    {
                        int digs = a.Count > 0 ? Math.Max(0, Math.Min(12, (int)ToNumber(a[0]))) : 0;
                        return num.ToString("F" + digs, CultureInfo.InvariantCulture);
                    });
                    case "toString": return (NativeScriptFunc)(a => ToScriptString(num));
                }
            }

            return null;
        }

        // ========================== TYPE CONVERSION & STDLIB ==========================

        public static bool IsTruthy(object v)
        {
            if (v == null) return false;
            if (v is bool b) return b;
            if (v is double d) return !double.IsNaN(d) && Math.Abs(d) > 0.0;
            if (v is string s) return s.Length > 0;
            return true;
        }

        /// <summary>Name of the running <c>cad.*</c> call. While it is set, a value that is not a number is an error.</summary>
        [ThreadStatic] internal static string StrictCall;

        public static double ToNumber(object v, double fallback = 0.0)
        {
            if (v == null) return fallback;
            if (v is double d)
            {
                if (StrictCall != null && (double.IsNaN(d) || double.IsInfinity(d)))
                    throw new CadScriptException($"{StrictCall}: координата или размер не является числом (NaN или бесконечность)");
                return d;
            }
            if (v is bool b) return b ? 1.0 : 0.0;
            if (v is string s && double.TryParse(s.Trim().Replace(',', '.'), NumberStyles.Float, CultureInfo.InvariantCulture, out double parsed))
                return parsed;
            if (StrictCall != null)
            {
                string got = v is List<object> ? "список" : v is Dictionary<string, object> ? "объект" : v is string ? $"'{v}'" : "значение другого типа";
                throw new CadScriptException($"{StrictCall}: ожидалось число, получено: {got}");
            }
            return fallback;
        }

        public static string ToScriptString(object v)
        {
            if (v == null) return "";
            if (v is string s) return s;
            if (v is bool b) return b ? "true" : "false";
            if (v is double d)
            {
                if (Math.Abs(d - Math.Round(d)) < 1e-10 && Math.Abs(d) < 1e15)
                    return ((long)Math.Round(d)).ToString(CultureInfo.InvariantCulture);
                return d.ToString("G12", CultureInfo.InvariantCulture);
            }
            if (v is List<object> list)
                return "[" + string.Join(", ", list.Select(ToScriptString)) + "]";
            if (v is Dictionary<string, object> dict)
            {
                if (dict.TryGetValue("__error", out var isErr) && isErr is bool eb && eb &&
                    dict.TryGetValue("message", out var errMsg))
                    return ToScriptString(errMsg);
                return "{" + string.Join(", ", dict.Select(kv => kv.Key + ": " + ToScriptString(kv.Value))) + "}";
            }
            return v.ToString();
        }

        public static bool ValuesEqual(object a, object b)
        {
            if (a == null && b == null) return true;
            if (a == null || b == null) return false;
            if (a is double da && b is double db) return Math.Abs(da - db) < 1e-10;
            return Equals(a, b);
        }

        public static object FromJToken(JToken tok)
        {
            if (tok == null || tok.Type == JTokenType.Null || tok.Type == JTokenType.Undefined) return null;
            if (tok.Type == JTokenType.Boolean) return tok.Value<bool>();
            if (tok.Type == JTokenType.Integer || tok.Type == JTokenType.Float) return tok.Value<double>();
            if (tok.Type == JTokenType.String) return tok.Value<string>();
            if (tok is JArray arr) return arr.Select(FromJToken).ToList();
            if (tok is JObject obj)
            {
                var d = new Dictionary<string, object>(StringComparer.Ordinal);
                foreach (var p in obj.Properties()) d[p.Name] = FromJToken(p.Value);
                return d;
            }
            return tok.ToString();
        }

        public static JToken ToJToken(object val)
        {
            if (val == null) return JValue.CreateNull();
            if (val is bool b) return new JValue(b);
            if (val is double d) return new JValue(d);
            if (val is string s) return new JValue(s);
            if (val is List<object> list) return new JArray(list.Select(ToJToken));
            if (val is Dictionary<string, object> dict)
            {
                var obj = new JObject();
                foreach (var kv in dict) obj[kv.Key] = ToJToken(kv.Value);
                return obj;
            }
            return new JValue(ToScriptString(val));
        }

        public static void PopulateStandardLibrary(ScriptEnv env)
        {
            var mathObj = new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["PI"] = Math.PI,
                ["E"] = Math.E,
                ["SQRT2"] = Math.Sqrt(2.0),
                ["sin"] = (NativeScriptFunc)(a => Math.Sin(ToNumber(a.ElementAtOrDefault(0)))),
                ["cos"] = (NativeScriptFunc)(a => Math.Cos(ToNumber(a.ElementAtOrDefault(0)))),
                ["tan"] = (NativeScriptFunc)(a => Math.Tan(ToNumber(a.ElementAtOrDefault(0)))),
                ["asin"] = (NativeScriptFunc)(a => Math.Asin(ToNumber(a.ElementAtOrDefault(0)))),
                ["acos"] = (NativeScriptFunc)(a => Math.Acos(ToNumber(a.ElementAtOrDefault(0)))),
                ["atan"] = (NativeScriptFunc)(a => Math.Atan(ToNumber(a.ElementAtOrDefault(0)))),
                ["atan2"] = (NativeScriptFunc)(a => Math.Atan2(ToNumber(a.ElementAtOrDefault(0)), ToNumber(a.ElementAtOrDefault(1)))),
                ["sinh"] = (NativeScriptFunc)(a => Math.Sinh(ToNumber(a.ElementAtOrDefault(0)))),
                ["cosh"] = (NativeScriptFunc)(a => Math.Cosh(ToNumber(a.ElementAtOrDefault(0)))),
                ["tanh"] = (NativeScriptFunc)(a => Math.Tanh(ToNumber(a.ElementAtOrDefault(0)))),
                ["sqrt"] = (NativeScriptFunc)(a => Math.Sqrt(Math.Max(0.0, ToNumber(a.ElementAtOrDefault(0))))),
                ["abs"] = (NativeScriptFunc)(a => Math.Abs(ToNumber(a.ElementAtOrDefault(0)))),
                ["pow"] = (NativeScriptFunc)(a => Math.Pow(ToNumber(a.ElementAtOrDefault(0)), ToNumber(a.ElementAtOrDefault(1)))),
                ["exp"] = (NativeScriptFunc)(a => Math.Exp(ToNumber(a.ElementAtOrDefault(0)))),
                ["log"] = (NativeScriptFunc)(a => Math.Log(Math.Max(1e-12, ToNumber(a.ElementAtOrDefault(0))))),
                ["log10"] = (NativeScriptFunc)(a => Math.Log10(Math.Max(1e-12, ToNumber(a.ElementAtOrDefault(0))))),
                ["floor"] = (NativeScriptFunc)(a => Math.Floor(ToNumber(a.ElementAtOrDefault(0)))),
                ["ceil"] = (NativeScriptFunc)(a => Math.Ceiling(ToNumber(a.ElementAtOrDefault(0)))),
                ["round"] = (NativeScriptFunc)(a => Math.Round(ToNumber(a.ElementAtOrDefault(0)))),
                ["trunc"] = (NativeScriptFunc)(a => Math.Truncate(ToNumber(a.ElementAtOrDefault(0)))),
                ["sign"] = (NativeScriptFunc)(a => (double)Math.Sign(ToNumber(a.ElementAtOrDefault(0)))),
                ["hypot"] = (NativeScriptFunc)(a => Math.Sqrt(a.Sum(x => { double v = ToNumber(x); return v * v; }))),
                ["min"] = (NativeScriptFunc)(a => a.Count == 0 ? 0.0 : a.Min(x => ToNumber(x))),
                ["max"] = (NativeScriptFunc)(a => a.Count == 0 ? 0.0 : a.Max(x => ToNumber(x)))
            };
            env.Define("Math", mathObj);

            // Global CAD math shortcuts (no `Math.` boilerplate needed!)
            env.Define("PI", Math.PI);
            env.Define("TAU", Math.PI * 2.0);
            foreach (var k in new[] { "sin", "cos", "tan", "asin", "acos", "atan", "atan2", "sqrt", "abs", "pow", "hypot", "min", "max", "floor", "ceil", "round", "sign" })
                env.Define(k, mathObj[k]);

            env.Define("rad", (NativeScriptFunc)(a => ToNumber(a.ElementAtOrDefault(0)) * Math.PI / 180.0));
            env.Define("deg", (NativeScriptFunc)(a => ToNumber(a.ElementAtOrDefault(0)) * 180.0 / Math.PI));
            env.Define("lerp", (NativeScriptFunc)(a =>
            {
                double x = ToNumber(a.ElementAtOrDefault(0));
                double y = ToNumber(a.ElementAtOrDefault(1));
                double t = ToNumber(a.ElementAtOrDefault(2));
                return x + (y - x) * t;
            }));
            env.Define("clamp", (NativeScriptFunc)(a =>
            {
                double v = ToNumber(a.ElementAtOrDefault(0));
                double lo = ToNumber(a.ElementAtOrDefault(1));
                double hi = ToNumber(a.ElementAtOrDefault(2));
                return Math.Max(lo, Math.Min(hi, v));
            }));
            env.Define("dist", (NativeScriptFunc)(a =>
            {
                if (a.Count >= 4)
                {
                    double dx = ToNumber(a[2]) - ToNumber(a[0]);
                    double dy = ToNumber(a[3]) - ToNumber(a[1]);
                    return Math.Sqrt(dx * dx + dy * dy);
                }
                if (a.Count >= 2 && a[0] is List<object> p1 && a[1] is List<object> p2 && p1.Count >= 2 && p2.Count >= 2)
                {
                    double dx = ToNumber(p2[0]) - ToNumber(p1[0]);
                    double dy = ToNumber(p2[1]) - ToNumber(p1[1]);
                    return Math.Sqrt(dx * dx + dy * dy);
                }
                return 0.0;
            }));
            env.Define("polar", (NativeScriptFunc)(a =>
            {
                double x = ToNumber(a.ElementAtOrDefault(0));
                double y = ToNumber(a.ElementAtOrDefault(1));
                double r = ToNumber(a.ElementAtOrDefault(2));
                double angRad = ToNumber(a.ElementAtOrDefault(3)) * Math.PI / 180.0;
                return new List<object> { x + r * Math.Cos(angRad), y + r * Math.Sin(angRad) };
            }));
            env.Define("midpoint", (NativeScriptFunc)(a =>
            {
                if (a.Count >= 2 && a[0] is List<object> p1 && a[1] is List<object> p2 && p1.Count >= 2 && p2.Count >= 2)
                    return new List<object> { (ToNumber(p1[0]) + ToNumber(p2[0])) * 0.5, (ToNumber(p1[1]) + ToNumber(p2[1])) * 0.5 };
                return new List<object> { 0.0, 0.0 };
            }));
            env.Define("range", (NativeScriptFunc)(a =>
            {
                double start = 0, end = 0, step = 1;
                if (a.Count == 1) { end = ToNumber(a[0]); }
                else if (a.Count >= 2) { start = ToNumber(a[0]); end = ToNumber(a[1]); if (a.Count >= 3) step = ToNumber(a[2], 1.0); }
                if (Math.Abs(step) < 1e-9) step = 1.0;
                var list = new List<object>();
                int guard = 0;
                if (step > 0)
                    for (double v = start; v < end - 1e-9 && guard++ < 5000; v += step) list.Add(v);
                else
                    for (double v = start; v > end + 1e-9 && guard++ < 5000; v += step) list.Add(v);
                return list;
            }));
            env.Define("linspace", (NativeScriptFunc)(a =>
            {
                double lo = ToNumber(a.ElementAtOrDefault(0));
                double hi = ToNumber(a.ElementAtOrDefault(1));
                int n = Math.Max(2, Math.Min(5000, (int)ToNumber(a.ElementAtOrDefault(2), 10)));
                var list = new List<object>(n);
                for (int i = 0; i < n; i++) list.Add(lo + (hi - lo) * ((double)i / (n - 1)));
                return list;
            }));

            // Standard JS global helpers
            env.Define("Number", (NativeScriptFunc)(a => ToNumber(a.ElementAtOrDefault(0))));
            env.Define("parseFloat", (NativeScriptFunc)(a => ToNumber(a.ElementAtOrDefault(0))));
            env.Define("parseInt", (NativeScriptFunc)(a => Math.Truncate(ToNumber(a.ElementAtOrDefault(0)))));
            env.Define("String", (NativeScriptFunc)(a => ToScriptString(a.ElementAtOrDefault(0))));
            env.Define("Boolean", (NativeScriptFunc)(a => IsTruthy(a.ElementAtOrDefault(0))));
            env.Define("isNaN", (NativeScriptFunc)(a => a.Count == 0 || double.IsNaN(ToNumber(a[0], double.NaN))));
            env.Define("isFinite", (NativeScriptFunc)(a =>
            {
                if (a.Count == 0) return false;
                double d = ToNumber(a[0], double.NaN);
                return !double.IsNaN(d) && !double.IsInfinity(d);
            }));
            env.Define("Error", (NativeScriptFunc)(a => new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["__error"] = true,
                ["name"] = "Error",
                ["message"] = a.Count > 0 ? ToScriptString(a[0]) : "Error"
            }));

            env.Define("Array", new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["isArray"] = (NativeScriptFunc)(a => a.Count > 0 && a[0] is List<object>)
            });
            env.Define("Object", new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["keys"] = (NativeScriptFunc)(a => a.Count > 0 && a[0] is Dictionary<string, object> d ? d.Keys.Cast<object>().ToList() : new List<object>()),
                ["values"] = (NativeScriptFunc)(a => a.Count > 0 && a[0] is Dictionary<string, object> d ? d.Values.ToList() : new List<object>()),
                ["entries"] = (NativeScriptFunc)(a => a.Count > 0 && a[0] is Dictionary<string, object> d
                    ? d.Select(kv => (object)new List<object> { kv.Key, kv.Value }).ToList()
                    : new List<object>())
            });
            env.Define("JSON", new Dictionary<string, object>(StringComparer.Ordinal)
            {
                ["stringify"] = (NativeScriptFunc)(a => a.Count > 0 ? ToJToken(a[0]).ToString(Formatting.None) : "null"),
                ["parse"] = (NativeScriptFunc)(a => a.Count > 0 ? FromJToken(JToken.Parse(ToScriptString(a[0]))) : null)
            });
        }
    }
}
