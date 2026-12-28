"""Random frames and random pipe networks: AiCore against an independent solution (numpy, scipy).

  B=<build directory> python solvers_reference.py [frames] [networks]

Frames: direct stiffness method, load vectors by Gauss integration of the shape functions, internal forces by summing up the
loads on the cut-off part. Networks: node heads by Newton's method (scipy.optimize.root) instead of loop corrections.
"""
import math
import os
import sys

import numpy as np
from scipy.optimize import root

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from solvers_kit import Core  # noqa: E402

GP, GW = np.polynomial.legendre.leggauss(6)


def shapes(x, L):
    """Rows: ux, uy, uz, rx, ry, rz of the section at x from the 12 local end displacements."""
    s = x / L
    h = [1 - 3 * s**2 + 2 * s**3, L * (s - 2 * s**2 + s**3), 3 * s**2 - 2 * s**3, L * (s**3 - s**2)]
    d = [(-6 * s + 6 * s**2) / L, 1 - 4 * s + 3 * s**2, (6 * s - 6 * s**2) / L, 3 * s**2 - 2 * s]
    N = np.zeros((6, 12))
    N[0, 0], N[0, 6] = 1 - s, s
    N[3, 3], N[3, 9] = 1 - s, s
    N[1, [1, 5, 7, 11]] = h
    N[5, [1, 5, 7, 11]] = d
    N[2, [2, 8]], N[2, [4, 10]] = [h[0], h[2]], [-h[1], -h[3]]
    N[4, [2, 8]], N[4, [4, 10]] = [-d[0], -d[2]], [d[1], d[3]]
    return N


def curvature(x, L):
    """Second derivatives of uy and uz."""
    s = x / L
    c = [(-6 + 12 * s) / L**2, (-4 + 6 * s) / L, (6 - 12 * s) / L**2, (-2 + 6 * s) / L]
    B = np.zeros((2, 12))
    B[0, [1, 5, 7, 11]] = c
    B[1, [2, 8]], B[1, [4, 10]] = [c[0], c[2]], [-c[1], -c[3]]
    return B


def element(m, L):
    EA, EIz, EIy, GJ = m["E"] * m["A"], m["E"] * m["Iz"], m["E"] * m["Iy"], m["G"] * m["J"]
    k = np.zeros((12, 12))
    for i, c in ((0, EA / L), (3, GJ / L)):
        k[np.ix_([i, i + 6], [i, i + 6])] += c * np.array([[1, -1], [-1, 1]])
    f = np.zeros(12)
    for g, w in zip(GP, GW):
        x, dx = L * (g + 1) / 2, w * L / 2
        B = curvature(x, L)
        k += dx * (EIz * np.outer(B[0], B[0]) + EIy * np.outer(B[1], B[1]))
        q = m["q1"] + (m["q2"] - m["q1"]) * x / L
        f += dx * shapes(x, L)[:3].T @ q
    for a, p in m["points"]:
        f += shapes(a, L).T @ p
    f[0] -= EA * 1.2e-5 * m["dt"]
    f[6] += EA * 1.2e-5 * m["dt"]
    return k, f


def axes(d, flat):
    ex = d / np.linalg.norm(d)
    if flat:
        return np.array([ex, [-ex[1], ex[0], 0], [0, 0, 1.0]])
    ref = np.array([0, 0, 1.0]) if abs(ex[1]) > 0.99 else np.array([0, 1.0, 0])
    ez = np.cross(ex, ref)
    ez /= np.linalg.norm(ez)
    return np.array([ex, np.cross(ez, ex), ez])


def solve_frame(nodes, members, flat):
    n = 6 * len(nodes)
    K, F, parts = np.zeros((n, n)), np.zeros(n), []
    for m in members:
        d = nodes[m["j"]]["x"] - nodes[m["i"]]["x"]
        L, R = np.linalg.norm(d), axes(d, flat)
        T = np.kron(np.eye(4), R)
        k, f = element(m, L)
        rel = [i + o for i, on in ((0, m["ri"]), (6, m["rj"])) if on for o in ((5,) if flat else (4, 5))]
        keep = [i for i in range(12) if i not in rel]
        kc, fc = np.zeros((12, 12)), np.zeros(12)
        if rel:
            inv = np.linalg.inv(k[np.ix_(rel, rel)])
            kc[np.ix_(keep, keep)] = k[np.ix_(keep, keep)] - k[np.ix_(keep, rel)] @ inv @ k[np.ix_(rel, keep)]
            fc[keep] = f[keep] - k[np.ix_(keep, rel)] @ inv @ f[rel]
        else:
            kc, fc = k, f
        dof = [6 * m["i"] + a for a in range(6)] + [6 * m["j"] + a for a in range(6)]
        K[np.ix_(dof, dof)] += T.T @ kc @ T
        F[dof] += T.T @ fc
        parts.append((dof, T, kc, fc, L))
    for i, nd in enumerate(nodes):
        F[6 * i:6 * i + 6] += nd["load"]
    Ks = K + np.diag(np.concatenate([nd["spring"] for nd in nodes]))
    fixed = np.concatenate([nd["fix"] for nd in nodes]).astype(bool)
    if flat:
        fixed |= np.tile([False, False, True, True, True, False], len(nodes))
    free = ~fixed
    u = np.zeros(n)
    u[free] = np.linalg.solve(Ks[np.ix_(free, free)], F[free])
    return u, K @ u - F, [kc @ (T @ u[dof]) - fc for dof, T, kc, fc, L in parts], [p[4] for p in parts], np.linalg.cond(Ks[np.ix_(free, free)])


def moments_at(m, end, L, x):
    """Mz and My on the cut at x, from the start end forces and the loads between."""
    mz, my = -end[5] + end[1] * x, -end[4] - end[2] * x
    y = x * (GP + 1) / 2
    for s, w in zip(y, GW * x / 2):
        q = m["q1"] + (m["q2"] - m["q1"]) * s / L
        mz += w * q[1] * (x - s)
        my -= w * q[2] * (x - s)
    for a, p in m["points"]:
        if a < x:
            mz += p[1] * (x - a) - p[5]
            my += -p[2] * (x - a) - p[4]
    return mz, my


def random_frame(rng, flat):
    nx, ny = rng.integers(1, 4), rng.integers(1, 4)
    nodes, members, index = [], [], {}
    for z in range(1 if flat else 2):
        for i in range(nx + 1):
            for j in range(ny + 1):
                index[i, j, z] = len(nodes)
                p = np.array([i * 5.0, j * 3.5, z * 4.0]) + rng.uniform(-0.6, 0.6, 3)
                if flat:
                    p[2] = 0
                nodes.append({"x": np.round(p, 3), "fix": np.zeros(6), "spring": np.zeros(6), "load": np.zeros(6)})
                nd = nodes[-1]
                if j == 0:
                    kind = rng.integers(0, 3)
                    nd["fix"][:] = 1 if kind < 2 else [1, 1, 1, 0, 0, 0]
                    if kind == 1:
                        nd["fix"][1], nd["spring"][1] = 0, 5e6
                elif rng.random() < 0.5:
                    nd["load"] = np.round(rng.uniform(-20, 20, 6), 2) * 1e3 * (np.array([1, 1, 0, 0, 0, 1]) if flat else 1)

    def add(a, b, beam):
        v = lambda s: np.round(rng.uniform(-s, s, 3), 2) * 1e3 * (np.array([1, 1, 0]) if flat else 1)
        L = np.linalg.norm(nodes[b]["x"] - nodes[a]["x"])
        m = {"i": a, "j": b, "E": 206e9, "G": 79e9, "A": rng.uniform(20, 90) * 1e-4, "Iz": rng.uniform(800, 20000) * 1e-8,
             "Iy": rng.uniform(200, 3000) * 1e-8, "J": rng.uniform(5, 500) * 1e-8, "q1": np.zeros(3), "q2": np.zeros(3), "points": [],
             "dt": 0.0, "ri": False, "rj": False}
        if rng.random() < 0.6:
            m["q1"] = m["q2"] = v(15)
            if rng.random() < 0.5:
                m["q2"] = m["q1"] * [1, rng.integers(-2, 3), 1]
        if rng.random() < 0.4:
            f, c = v(30), v(20)
            m["points"].append((round(rng.uniform(0.1, 0.9) * L, 3), np.concatenate([f, [0, 0, c[2]] if flat else c])))
        if rng.random() < 0.15:
            m["dt"] = float(rng.integers(-40, 40))
        if beam and rng.random() < 0.25:
            m["rj" if rng.random() < 0.5 else "ri"] = True
        members.append(m)

    for z in range(1 if flat else 2):
        for i in range(nx + 1):
            for j in range(ny):
                add(index[i, j, z], index[i, j + 1, z], False)
        for i in range(nx):
            for j in range(1, ny + 1):
                add(index[i, j, z], index[i + 1, j, z], True)
    if not flat:
        for i in range(nx + 1):
            for j in range(1, ny + 1):
                add(index[i, j, 0], index[i, j, 1], True)
    return nodes, members


def frame_json(nodes, members, flat):
    U, D = ("fx_kn", "fy_kn", "fz_kn", "mx_knm", "my_knm", "mz_knm"), ("ux", "uy", "uz", "rx", "ry", "rz")
    S = ("kx_kn_m", "ky_kn_m", "kz_kn_m", "krx_knm_rad", "kry_knm_rad", "krz_knm_rad")
    use = (0, 1, 5) if flat else range(6)
    jn, jm, nl, ml = [], [], [], []
    for i, nd in enumerate(nodes):
        o = {"id": "N%d" % i, "x": nd["x"][0], "y": nd["x"][1]}
        if not flat:
            o["z"] = nd["x"][2]
        o.update({"fix_" + D[a]: True for a in use if nd["fix"][a]})
        o.update({S[a]: nd["spring"][a] / 1e3 for a in use if nd["spring"][a]})
        jn.append(o)
        if nd["load"].any():
            nl.append(dict({"node": "N%d" % i}, **{U[a]: nd["load"][a] / 1e3 for a in use if nd["load"][a]}))
    for i, m in enumerate(members):
        o = {"id": "M%d" % i, "start": "N%d" % m["i"], "end": "N%d" % m["j"], "E_gpa": 206, "G_gpa": 79, "A_cm2": m["A"] * 1e4, "Iz_cm4": m["Iz"] * 1e8,
             "Iy_cm4": m["Iy"] * 1e8, "J_cm4": m["J"] * 1e8, "Wz_cm3": 500, "Wy_cm3": 100}
        if m["dt"]:
            o["delta_t_c"] = m["dt"]
        if m["ri"]:
            o["release_i"] = True
        if m["rj"]:
            o["release_j"] = True
        jm.append(o)
        if m["q1"].any():
            q = {"member": "M%d" % i, "qx_kn_m": m["q1"][0] / 1e3, "q1_y_kn_m": m["q1"][1] / 1e3, "q2_y_kn_m": m["q2"][1] / 1e3}
            if not flat:
                q["qz_kn_m"] = m["q1"][2] / 1e3
            ml.append(q)
        for a, p in m["points"]:
            names = ("px_kn", "py_kn", "pz_kn", "mx_knm", "my_knm", "mz_knm")
            ml.append(dict({"member": "M%d" % i, "type": "point", "a_m": a}, **{names[b]: p[b] / 1e3 for b in use if p[b]}))
    return {"dimension": "2d" if flat else "3d", "nodes": jn, "members": jm, "nodal_loads": nl, "member_loads": ml}


def check_frames(core, count):
    bad, rng = 0, np.random.default_rng(6)
    for case in range(count):
        flat = case % 2 == 0
        nodes, members = random_frame(rng, flat)
        u, r, ends, lengths, cond = solve_frame(nodes, members, flat)
        res = core.calc("frame_beam_2d_3d_fea", frame_json(nodes, members, flat))
        errors = []
        if not res.get("ok"):
            errors.append("refused: %s" % res.get("error_message", res.get("error", str(res)[:200])))
        else:
            det = res["details"]
            scale_u, scale_r = max(1e-6, np.abs(u.reshape(-1, 6)[:, :3]).max()), max(1.0, np.abs(r).max())
            keys = ("ux_mm", "uy_mm", "uz_mm")
            for i, d in enumerate(det["displacements"]):
                for a, k in enumerate(keys):
                    if k in d and abs(d[k] / 1e3 - u[6 * i + a]) > 1e-3 * scale_u + 1e-7:
                        errors.append("%s %s %g instead of %g" % (d["node"], k, d[k], u[6 * i + a] * 1e3))
            for d in det["reactions"]:
                i = int(d["node"][1:])
                for a, k in enumerate(("Rx_kn", "Ry_kn", "Rz_kn", "Mx_knm", "My_knm", "Mz_knm")):
                    if k in d and (nodes[i]["fix"][a] or nodes[i]["spring"][a]) and abs(d[k] * 1e3 - r[6 * i + a]) > 1e-3 * scale_r + 1:
                        errors.append("%s %s %g instead of %g" % (d["node"], k, d[k], r[6 * i + a] / 1e3))
            if not det["equilibrium_check"]["balanced"]:
                errors.append("not balanced")
            peak = 0.0
            for m, e, L in zip(members, ends, lengths):
                xs = list(np.linspace(0, L, 801)) + [a + s for a, _ in m["points"] for s in (-1e-9, 1e-9)]
                peak = max(peak, max(max(map(abs, moments_at(m, e, L, x))) for x in xs))
            if abs(res["outputs"]["M_max_knm"]["value"] if isinstance(res["outputs"]["M_max_knm"], dict) else res["outputs"]["M_max_knm"]) * 1e3 < 0.999 * peak - 1:
                errors.append("M_max %s, the largest moment is %g" % (res["outputs"]["M_max_knm"], peak / 1e3))
        if errors:
            bad += 1
            if bad <= 6:
                print("frame %d (%s, cond %.1e): %s" % (case, "2d" if flat else "3d", cond, "; ".join(errors[:3])))
    print("frames: %d of %d differ" % (bad, count))
    return bad


def loss(q, b, rho, nu):
    d = b["d"]
    A = math.pi * d * d / 4
    v = abs(q) / A
    if v < 1e-15:
        return 0.0
    re = v * d / nu
    lam = 64 / re if re < 2320 else 0.11 * (b["k"] / d + 68 / re) ** 0.25
    return math.copysign((lam * b["L"] / d + b["zeta"]) * rho * v * v / 2, q)


def flow(dp, b, rho, nu):
    lo, hi = 0.0, 10.0
    for _ in range(90):
        mid = (lo + hi) / 2
        if loss(mid, b, rho, nu) < abs(dp):
            lo = mid
        else:
            hi = mid
    return math.copysign((lo + hi) / 2, dp)


def check_networks(core, count):
    rng, bad = np.random.default_rng(7), 0
    for case in range(count):
        n, loops = int(rng.integers(3, 12)), int(rng.integers(0, 4))
        edges = [(int(rng.integers(0, i)), i) for i in range(1, n)]
        for _ in range(loops):
            a, b = sorted(rng.choice(n, 2, replace=False).tolist())
            if (a, b) not in edges:
                edges.append((a, b))
        temp = float(rng.choice([10, 20, 50, 80]))
        rho, nu = {10: (999.7, 1.306e-6), 20: (998.2, 1.003e-6), 50: (988.0, 0.553e-6), 80: (971.8, 0.364e-6)}[temp]
        br = [{"u": a, "v": b, "L": round(float(rng.uniform(5, 120)), 1), "d": float(rng.choice([32, 40, 50, 65, 80, 100])) / 1e3,
               "zeta": round(float(rng.uniform(0, 8)), 1), "k": 2e-4} for a, b in edges]
        for b in br:
            if rng.random() < 0.5:
                b["u"], b["v"] = b["v"], b["u"]
        dem = np.array([0.0] + [round(float(rng.uniform(0.05, 2.0)), 2) if rng.random() < 0.7 else 0.0 for _ in range(n - 1)])
        if dem.sum() == 0:
            dem[-1] = 1.0
        z = np.array([0.0] + [round(float(rng.uniform(-3, 12)), 1) for _ in range(n - 1)])
        # unknown: flow of every branch and pressure of every node but the source
        q0 = np.ones(len(br)) * dem.sum() / 3

        def system(x):
            q, p = x[:len(br)], np.concatenate([[0.0], x[len(br):]])
            bal = -dem.copy()
            f = []
            for i, b in enumerate(br):
                bal[b["u"]] -= q[i]
                bal[b["v"]] += q[i]
                f.append((p[b["u"]] - p[b["v"]]) - loss(q[i] / 1e3, b, rho, nu) / 1e3)
            return np.concatenate([bal[1:], f])

        sol = None
        for start in (1.0, 0.3, -0.5, 3.0):
            sol = root(system, np.concatenate([q0 * start, -np.ones(n - 1) * start]), method="hybr", options={"xtol": 1e-12, "maxfev": 20000})
            if np.abs(sol.fun).max() < 1e-6:
                break
        if np.abs(sol.fun).max() > 1e-6:
            continue
        q, p = sol.x[:len(br)], np.concatenate([[0.0], sol.x[len(br):]])
        need = max(-p[i] * 1e3 + rho * 9.80665 * z[i] for i in range(1, n) if dem[i] > 0)
        doc = {"medium": "water", "fluid_temp_c": temp, "nodes": [{"id": "N0", "role": "source"}] +
               [dict({"id": "N%d" % i, "role": "terminal" if dem[i] else "junction", "elevation_m": z[i]}, **({"demand_ls": dem[i]} if dem[i] else {})) for i in range(1, n)],
               "branches": [{"id": "B%d" % i, "from": "N%d" % b["u"], "to": "N%d" % b["v"], "length_m": b["L"], "diameter_mm": b["d"] * 1e3, "zeta_local": b["zeta"],
                             "roughness_mm": 0.2} for i, b in enumerate(br)]}
        res, errors = core.calc("hydraulic_duct_network_solver", doc), []
        if not res.get("ok"):
            errors.append("refused: " + str(res.get("error_message", res))[:200])
        else:
            for i, b in enumerate(res["details"]["branches"]):
                if abs(b["flow_ls"] - q[i]) > 2e-3 * dem.sum() + 1e-3:
                    errors.append("%s %g l/s instead of %g" % (b["id"], b["flow_ls"], q[i]))
            h = res["outputs"]["H_req_pa"]
            h = h["value"] if isinstance(h, dict) else h
            if abs(h - max(0.0, need)) > 3e-3 * abs(need) + 3:
                errors.append("head %g Pa instead of %g" % (h, need))
        if errors:
            bad += 1
            if bad <= 6:
                print("network %d (%d nodes, %d branches): %s" % (case, n, len(br), "; ".join(errors[:3])))
    print("networks: %d of %d differ" % (bad, count))
    return bad


if __name__ == "__main__":
    core = Core(os.environ["B"])
    frames = int(sys.argv[1]) if len(sys.argv) > 1 else 300
    networks = int(sys.argv[2]) if len(sys.argv) > 2 else 200
    sys.exit(1 if check_frames(core, frames) + check_networks(core, networks) else 0)
