"""Finished sheets made through the public tools and measured with ezdxf and PyMuPDF (never with the engine itself).

  python sheets_kit.py make  <out_dir> [case ...]     build the sheets through `AiCoreCheck --mcp`
  python sheets_kit.py check <out_dir> [case ...]     check the DXF and PDF files, print the remarks
  python sheets_kit.py png   <out_dir> <scale> <case>[:layout] ...   pictures for looking at

Needs ezdxf, PyMuPDF and Pillow; AICORE_CHECK names the binary. Expected sizes: GOST 2.301-68 tables 1 and 2;
GOST R 21.101-2020 and 2026 forms 3-6 and figure "Zh.1"; GOST 21.110 and GOST R 21.101 form 7 for the tables.
"""
import json, os, re, subprocess, sys

FORMATS = {  # short x long, mm
    'A4': (210, 297), 'A3': (297, 420), 'A2': (420, 594), 'A1': (594, 841), 'A0': (841, 1189),
    'A0x2': (1189, 1682), 'A0x3': (1189, 2523), 'A1x3': (841, 1783), 'A1x4': (841, 2378),
    'A2x3': (594, 1261), 'A2x4': (594, 1682), 'A2x5': (594, 2102),
    'A3x3': (420, 891), 'A3x4': (420, 1189), 'A3x5': (420, 1486), 'A3x6': (420, 1783), 'A3x7': (420, 2080),
    'A4x3': (297, 630), 'A4x4': (297, 841), 'A4x5': (297, 1051), 'A4x6': (297, 1261), 'A4x7': (297, 1471),
    'A4x8': (297, 1682), 'A4x9': (297, 1892)}
STAMP_H = {1: 55, 3: 55, 4: 55, 5: 40, 6: 15}
# Reduction and enlargement scales of GOST 2.302-68, plus those allowed for site plans.
SCALES = [1, 2, 2.5, 4, 5, 10, 15, 20, 25, 40, 50, 75, 100, 200, 400, 500, 800, 1000, 2000, 5000, 10000, 20000, 25000, 50000]
SCALES += [1 / s for s in (2, 2.5, 4, 5, 10, 20, 40, 50, 100)]


class Mcp:
    def __init__(self, cwd):
        self.p = subprocess.Popen([os.environ['AICORE_CHECK'], '--mcp', '--workspace', cwd, '--mode', 'autonomous'], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, cwd=cwd, text=True, bufsize=1)
        self.i = 0
        self.req('initialize', {'protocolVersion': '2024-11-05', 'capabilities': {}, 'clientInfo': {'name': 'sheets', 'version': '1'}})

    def req(self, method, params):
        self.i += 1
        self.p.stdin.write(json.dumps({'jsonrpc': '2.0', 'id': self.i, 'method': method, 'params': params}) + '\n')
        self.p.stdin.flush()
        for line in self.p.stdout:
            try:
                o = json.loads(line)
            except ValueError:
                continue
            if o.get('id') == self.i:
                return o
        return {'dead': self.p.wait()}

    def call(self, name, args):
        o = self.req('tools/call', {'name': name, 'arguments': args})
        t = o.get('result', {}).get('content', [{}])[0].get('text', '') if 'result' in o else json.dumps(o)
        try:
            return json.loads(t)
        except ValueError:
            return {'raw': t}


# ---------------------------------------------------------------- cases
STAMP = {'code': '2026-14-АР', 'project_name': 'Жилой дом на 24 квартиры, г. Тверь, ул. Садовая, 5', 'building_name': 'Секция 1',
         'stage': 'Р', 'sheet': '3', 'total_sheets': '12', 'organization': 'ООО «Проект»', 'developer': 'Иванова',
         'checker': 'Соколов', 'gip': 'Кузнецов', 'norm_control': 'Белова', 'date': '06.02.26'}
LONG = dict(STAMP, code='ТВ-2026/14-ПИР-СТ-0007-ИОС5.1-АР.КЖ.ЭОМ.ГЧ-0125',
            project_name='Реконструкция административно-бытового корпуса с надстройкой двух этажей и пристройкой котельной '
                         'на территории действующего предприятия по адресу: Тверская область, г. Вышний Волочёк, Казанский проспект, д. 104, корп. 3',
            building_name='Административно-бытовой корпус с надстройкой, пристройкой и встроенным тепловым пунктом (реконструкция)',
            organization='Общество с ограниченной ответственностью «Проектно-изыскательский институт „Верхневолжскпроект“»',
            developer='Константинопольская', checker='Преображенская-Новгородцева')


def sheet(title, base=STAMP, **kw):
    return dict(base, name=kw.pop('name', 'Лист 1'), drawing_title=title, **kw)


def plan(nx, ny, sx=6000, sy=5000):
    X, Y = nx * sx, ny * sy
    walls = [{'from': a, 'to': b, 'thickness': 380, 'material': 'кирпич'} for a, b in
             (([0, 0], [X, 0]), ([X, 0], [X, Y]), ([X, Y], [0, Y]), ([0, Y], [0, 0]))]
    walls += [{'from': [i * sx, 0], 'to': [i * sx, Y], 'thickness': 120} for i in range(1, nx)]
    ops = [{'type': 'window', 'wall': 0, 'offset': sx * i + 2000, 'width': 1500, 'mark': f'ОК-{i + 1}'} for i in range(nx)]
    ops += [{'type': 'door', 'wall': 2, 'offset': 1000, 'width': 1000, 'mark': 'Д-1'}]
    rooms = [{'num': str(101 + i), 'name': n, 'rect': [i * sx + 100, 200, (i + 1) * sx - 100, Y - 200], 'category': 'В4'}
             for i, n in zip(range(nx), ['Вестибюль', 'Кабинет', 'Помещение хранения и обработки архивных документов', 'Санузел'] * 20)]
    return dict(spds_grid={'origin': [0, 0], 'x_spacings': [sx] * nx, 'y_spacings': [sy] * ny, 'include_dimensions': True},
                plan_elements={'walls': walls, 'openings': ops, 'rooms': rooms, 'build_explication': True})


def oneline(n, long=False):
    names = ['Освещение', 'Розетки', 'Кондиционер', 'Насос'] if not long else \
        ['Рабочее и аварийное освещение коридоров и лестничных клеток второго этажа', 'Розеточная сеть кабинетов 201–215 (компьютерная)',
         'Приточная установка П1 с электрокалорифером', 'Насосная станция повышения давления']
    nodes = [{'id': 'QF0', 'symbol': 'breaker', 'label': 'QF0', 'params': '63 А'}] + \
            [{'id': f'QF{i}', 'symbol': 'breaker', 'label': f'QF{i}', 'params': 'C16'} for i in range(1, n + 1)]
    groups = [{'node_id': f'QF{i}', 'group': f'Гр.{i}', 'cable': 'ВВГнг(А)-LS 3х2,5' if not long else 'ВВГнг(А)-FRLSLTx 5х10', 'length_m': 20 + i,
               'power_kw': 1.5 + i % 3, 'cos_phi': 0.95, 'phases': 1, 'consumer': names[i % 4]} for i in range(1, n + 1)]
    return {'schematic': {'title': 'Щит распределительный ЩР-1', 'nodes': nodes, 'groups': groups, 'build_cable_journal': True,
                          'buses': [{'id': 'B1', 'start': [0, 0], 'end': [n * 30, 0], 'label': '~380/220 В, 50 Гц'}],
                          'connections': [{'from': 'QF0', 'to': f'QF{i}'} for i in range(1, n + 1)]}}


def spec(n, long=False):
    H = ['Поз.', 'Наименование и техническая характеристика', 'Тип, марка, обозначение документа, опросного листа', 'Код продукции',
         'Поставщик', 'Ед. измерения', 'Кол.', 'Масса 1 ед., кг', 'Примечание']
    nm = 'Клапан противопожарный нормально открытый с электроприводом с возвратной пружиной, предел огнестойкости EI 90, 220 В, 50 Гц, IP54' \
        if long else 'Кран шаровой латунный Ду 25'
    rows = [[str(i), nm + f' №{i}', 'КЛОП-1(90)-НО-600х400-МВ/S(220)-К-СН' if long else '11Б27п1', f'28.14.{i:03d}', 'Вентпром-Северо-Запад' if long else 'Арма',
             'шт.', str(i), '0,35', 'в комплекте с кронштейном' if i % 7 == 0 else ''] for i in range(1, n + 1)]
    return {'title': 'Спецификация оборудования, изделий и материалов', 'headers': H, 'rows': rows, 'preset': 'gost_21_110', 'paginate': True}


def profile(n, long=False):
    soil = ['суглинок', 'песок', 'глина']
    return {'profile': {'network_name': 'К1' if not long else 'Сеть хозяйственно-бытовой канализации К1 от выпуска корпуса 3 до существующего коллектора',
                        'pipe_diameter_mm': 200, 'h_scale': 500, 'v_scale': 100, 'groundwater_elev': 147.2,
                        'stations': [{'well': f'КК{i + 1}', 'chainage_m': round(i * 35.5, 2), 'ground_elev': round(150 + 0.35 * (i % 5), 2),
                                      'pipe_elev': round(148.2 - i * 0.05, 2), 'soil': soil[i % 3]} for i in range(n)]}}


def axon(n):
    r = [{'id': f'Ст{i + 1}', 'x': i * 6000, 'y': 0, 'z_start': 0, 'z_end': 9000, 'diameter': 25, 'floors': [0, 3000, 6000]} for i in range(n)]
    nodes = [{'id': f'M{i}', 'x': i * 6000, 'y': 0, 'z': -500} for i in range(n)]
    return {'axonometric': {'projection': 'iso30', 'system': 'В1', 'risers': r, 'nodes': nodes, 'build_spec_table': True,
                            'pipes': [{'from': f'M{i}', 'to': f'M{i + 1}', 'diameter': 50} for i in range(n - 1)]}}


PLATE = "cad.setLayer('0'); cad.rect(0,0,%g,%g); cad.circle(%g,%g,%g); cad.dim(0,0,%g,0,-%g);"


def plate(w, h, off):
    return PLATE % (w, h, w / 2, h / 2, h / 4, w, off)


DWG = {
    'plan': dict(plan(3, 1), scale='1:100', sheet=sheet('План 1 этажа', format='A3', form=3)),
    'plan_long': dict(plan(4, 2), scale='1:100', sheet=sheet('План первого этажа на отм. 0,000 с расстановкой технологического оборудования и мебели, '
                                                             'маркировочный план перегородок', LONG, format='A2', form=3)),
    'plan_portrait': dict(plan(2, 2), scale='1:100', sheet=sheet('План', format='A3', orientation='portrait', form=3)),
    'plan_a4': dict(plan(2, 1), scale='1:100', sheet=sheet('План', format='A4', form=3)),
    'plan_a4_land': dict(plan(2, 1), scale='1:100', sheet=sheet('План', format='A4', landscape=True, form=3)),
    'plan_big': dict(plan(26, 24), scale='1:200', sheet=sheet('План', format='A0', form=3)),
    'plan_a4x4': dict(plan(8, 2), scale='1:100', sheet=sheet('План', format='A4x4', form=3)),
    'plan_nostamp': dict(plan(3, 1), scale='1:100', sheet={'name': 'Лист 1', 'format': 'A3', 'form': 3}),
    'form1_part': {'cad_script': plate(200, 120, 15), 'scale': '1:2.5',
                   'sheet': sheet('Плита', format='A3', form=1, mass='2,4', material='Сталь С245 ГОСТ 27772-2021')},
    'form1_tiny': {'cad_script': plate(20, 12, 4), 'sheet': sheet('Втулка', format='A4', form=1, mass='0,02')},
    'form4_item': {'cad_script': plate(1200, 600, 120), 'scale': '1:10',
                   'sheet': sheet('Плита перекрытия ПК-1', format='A3', form=4, mass='850', material='Бетон B25')},
    'form5': {'cad_script': plate(1200, 600, 120), 'scale': '1:10', 'sheet': sheet('Общий вид изделия нетипового', format='A3', form=5)},
    'form6': {'cad_script': plate(1200, 600, 120), 'scale': '1:10', 'sheet': sheet('Общий вид', format='A3', form=6)},
    'views': dict(plan(3, 1), scale='1:100', sheet=sheet('План. Узлы 1, 2', format='A2', form=3, viewports=[
        {'model_bbox': [-3000, -3000, 20000, 7500], 'scale': '1:100', 'title': 'План 1 этажа'},
        {'model_bbox': [-500, -500, 1500, 1500], 'scale': '1:20', 'title': 'Узел 1'},
        {'model_bbox': [5000, -500, 7000, 1500], 'scale': '1:25', 'title': 'Узел 2'}])),
    'notes_long': dict(plan(3, 1), scale='1:100', sheet=sheet('План 1 этажа', format='A2', form=3, notes=[
        f'Пункт {i}. Все работы выполнять в соответствии с проектом производства работ, требованиями СП 70.13330 и указаниями изготовителя.' for i in range(1, 19)])),
    'oneline': dict(oneline(5), scale='1:1', sheet=sheet('Схема однолинейная ЩР-1', format='A3', form=3)),
    'oneline_big': dict(oneline(24, True), scale='1:1', sheet=sheet('Схема однолинейная', LONG, format='A1', form=3)),
    'axon': dict(axon(3), scale='1:100', sheet=sheet('Схема системы В1', format='A3', form=3)),
    'axon_big': dict(axon(12), scale='1:100', sheet=sheet('Схема системы В1', LONG, format='A2', form=3)),
    'profile': dict(profile(5), sheet=sheet('Профиль К1', format='A2', form=3)),
    'profile_big': dict(profile(22, True), sheet=sheet('Профиль К1', LONG, format='A1', form=3)),
    'road': {'road_corridor': {'name': 'Проезд 1', 'centerline': [[0, 0], [60000, 0], [110000, 40000]], 'curve_radius': 15000, 'lanes': 2},
             'scale': '1:500', 'sheet': sheet('План автомобильной дороги', format='A3', form=3)},
    'truss': {'steel_truss': {'mark': 'ФС-1', 'span_mm': 18000, 'height_mm': 2200, 'panels': 6}, 'scale': '1:50', 'sheet': sheet('Ферма ФС-1', format='A2', form=3)},
    'beam': {'reinforcement': {'mode': 'beam', 'width_mm': 300, 'height_mm': 600, 'length_mm': 6000, 'cover_mm': 30,
                               'top_bars': {'count': 2, 'diameter': 16, 'class': 'A500'}, 'bottom_bars': {'count': 4, 'diameter': 20, 'class': 'A500'},
                               'stirrups': {'diameter': 8, 'step_mm': 200}}, 'scale': '1:25', 'sheet': sheet('Балка Бм-1', format='A3', form=3)},
    'facade': {'detail_assembly': {'kind': 'facade', 'floors': [0, 3300, 6600], 'width_mm': 24000, 'title': 'Фасад 1–5'}, 'scale': '1:100',
               'sheet': sheet('Фасад 1–5', format='A2', form=3)},
    'pie': {'detail_assembly': {'kind': 'assembly', 'layers': [{'name': 'Штукатурка фасадная декоративная тонкослойная', 'thickness_mm': 8}, {'name': 'Минераловатный утеплитель', 'thickness_mm': 150},
                                                               {'name': 'Кладка из кирпича', 'thickness_mm': 380}, {'name': 'Штукатурка', 'thickness_mm': 20}], 'title': 'Узел 1'},
            'scale': '1:10', 'sheet': sheet('Узел 1', format='A4', form=3)},
    'cabinet': {'equipment_view': {'name': 'ЩР-1', 'width': 600, 'depth': 250, 'height': 1000, 'ip_rating': 'IP54', 'include_side_view': True,
                                   'compartments': [{'label': 'Ввод', 'type': 'breaker', 'qty': 1}, {'label': 'Группы', 'type': 'din', 'qty': 12}], 'build_spec_table': True},
                'scale': '1:10', 'sheet': sheet('Щит ЩР-1. Общий вид', format='A3', form=3)},
    'spec': {'tables': [spec(12)], 'sheet': sheet('Спецификация оборудования', format='A3', form=5, code='2026-14-ВК.СО', sheet='1')},
    'spec_long': {'tables': [spec(130, True)], 'sheet': sheet('Спецификация оборудования, изделий и материалов системы противодымной вентиляции', LONG, format='A3', code='2026-14-ОВ.СО')},
    'form7': dict(plan(2, 1), scale='1:100', tables=[{'title': 'Спецификация элементов', 'headers': ['Поз.', 'Обозначение', 'Наименование', 'Кол.', 'Масса ед., кг', 'Приме-чание'],
                  'col_widths': [15, 60, 65, 10, 15, 20], 'dock': 'above_stamp',
                  'rows': [[str(i), 'ГОСТ 948-2016', f'Перемычка {i}ПБ13-1', str(i), '54', ''] for i in range(1, 9)]}], sheet=sheet('План перемычек', format='A2', form=3)),
    'general': {'general_data': dict(STAMP, format='A2', sheets_list=[{'sheet': str(i), 'name': f'План {i} этажа на отм. +' + f'{3.3 * i:.3f}'.replace('.', ','), 'note': ''} for i in range(1, 26)],
                                     reference_docs=[{'designation': 'ГОСТ 21.501-2018', 'name': 'Правила выполнения рабочей документации', 'note': ''}] * 9,
                                     general_notes=['Рабочая документация разработана на основании задания на проектирование и утверждённой проектной документации.'] * 14)},
    'album': dict(plan(3, 1), scale='1:100', sheets=[sheet('План 1 этажа', name='Лист 1', format='A3', form=3, sheet='1', total_sheets='3'),
                                                     sheet('План 1 этажа. Кладочный', name='Лист 2', format='A2', form=3, sheet='2', total_sheets=''),
                                                     sheet('План 1 этажа. Фрагмент', name='Лист 3', format='A4', form=6, sheet='3', total_sheets='')]),
    'auto': dict(plan(3, 1), auto_sheet=True),
}


def twin():
    at = lambda x, y, dx=0, dy=0: {'axis_x': x, 'axis_y': y, 'dx_mm': dx, 'dy_mm': dy}
    def lvl(i, n, z, *m):
        return dict({'id': i, 'name': n, 'coord_mm': z}, **({'meta': {'slab_thickness_mm': m[0], 'clear_height_mm': m[1]}} if m else {}))
    def room(i, num, name, lv, x0, y0, x1, y1):
        return {'id': i, 'number': num, 'name': name, 'level': lv, 'bounds_mm': [x0, y0, x1, y1],
                'area_m2': round((x1 - x0) * (y1 - y0) / 1e6, 2)}
    walls, ops, rooms = [], [], []
    for n in '12':
        L = 'L' + n
        for i, t, a, b in (('S', 'E', at('1', 'А'), at('3', 'А')), ('N', 'E', at('1', 'Б'), at('3', 'Б')), ('W', 'E', at('1', 'А'), at('1', 'Б')),
                           ('O', 'E', at('3', 'А'), at('3', 'Б')), ('M', 'I', at('2', 'А'), at('2', 'Б'))):
            walls.append({'id': f'W{n}_{i}', 'level': L, 'type': t, 'from': a, 'to': b})
        ops += [{'id': f'O{n}_1', 'mark': 'ОК-1', 'kind': 'window', 'host_wall_id': f'W{n}_S', 'offset_mm': 1000, 'width_mm': 1510, 'height_mm': 1500, 'sill_mm': 900},
                {'id': f'O{n}_2', 'mark': 'Д-1', 'kind': 'door', 'host_wall_id': f'W{n}_M', 'offset_mm': 1200, 'width_mm': 910, 'height_mm': 2100, 'sill_mm': 0, 'swing': 'inward'}]
        rooms += [room(f'R{n}_1', n + '01', 'Гостиная', L, 190, 190, 5875, 7610), room(f'R{n}_2', n + '02', 'Спальня и гардеробная', L, 6125, 190, 9310, 7610)]
    return {'schema_version': 1, 'domain': 'aec_building_v1',
            'project': {'code': '2026-14', 'name': 'Жилой дом, г. Тверь, ул. Садовая, 5', 'stage': 'Р', 'units': 'mm', 'standards_profile': 'RU_GOST'},
            'datums': {'x': [{'id': '1', 'coord_mm': 0}, {'id': '2', 'coord_mm': 6000}, {'id': '3', 'coord_mm': 9500}],
                       'y': [{'id': 'А', 'coord_mm': 0}, {'id': 'Б', 'coord_mm': 7800}],
                       'z': [lvl('L1', '1 этаж', 0, 220, 2980), lvl('L2', '2 этаж', 3200, 220, 2980), lvl('L3', 'Кровля', 6400)]},
            'domain_data': {'wall_types': [{'id': 'E', 'thickness_mm': 380, 'load_bearing': True, 'material': 'Кирпич'}, {'id': 'I', 'thickness_mm': 250, 'load_bearing': True}],
                            'walls': walls, 'openings': ops, 'rooms': rooms,
                            'roof': {'type': 'gable', 'base_level': 'L3', 'ridge_elevation_mm': 9000, 'overhang_mm': 500}}}


def make(out, only):
    os.makedirs(out, exist_ok=True)
    m = Mcp(out)
    res = {}
    log = os.path.join(out, 'results.json')
    if os.path.exists(log):
        res = json.load(open(log))
    P = lambda n: os.path.join(out, n)

    def run(name, tool, args):
        r = m.call(tool, args)
        res[name] = r
        w = [str(x)[:230] for d in (r, r.get('result') or {}) if isinstance(d, dict)
             for k, v in d.items() if isinstance(v, list) and re.search('warn|note|assum|empty|missing|issue', k) for x in v]
        print(name, 'ok' if r.get('ok') else 'FAIL ' + json.dumps(r, ensure_ascii=False)[:400], '|', ' ; '.join(w)[:700])

    for n, a in DWG.items():
        if only and n not in only:
            continue
        run(n, 'build_dwg_drawing', dict(a, output_path=P(n + '.dxf'), format='dxf', also_export_pdf=True, also_render_preview=False))
    if not only or 'publish' in only:
        run('publish', 'publish_dwg_album', {'drawings': [{'file_path': P(n + '.dxf')} for n in ('album', 'plan_a4x4', 'form1_part', 'spec')],
                                             'output_path': P('publish.pdf'), 'render_contact_sheet': False})
    if not only or 'twin' in only:
        json.dump(twin(), open(P('project_twin.json'), 'w'), ensure_ascii=False)
        run('twin', 'build_project_package_from_twin', {'twin_path': P('project_twin.json'), 'output_dir': P('twin'), 'disciplines': ['AR', 'EOM'], 'include_ifc': True})
        run('twin_plan', 'build_dwg_from_twin', {'file_path': P('project_twin.json'), 'output_path': P('twin_plan.dxf'), 'level': 'L1', 'also_render_preview': False})
        run('twin_elev', 'project_2d_elevations_and_sections', {'file_path': P('project_twin.json'), 'output_path': P('twin_elev.dxf'), 'also_render_preview': False})
    if not only or 'ifc' in only:
        ifc = next((os.path.join(d, f) for d, _, fs in os.walk(P('twin')) for f in fs if f.endswith('.ifc')), None)
        if ifc:
            run('ifc', 'slice_ifc_to_dwg', {'file_path': ifc, 'output_path': P('ifc.dxf'), 'project_code': '2026-14-АР', 'project_name': 'Жилой дом', 'stage': 'Р', 'also_render_preview': False})
            run('ifc_single', 'slice_ifc_to_dwg', {'file_path': ifc, 'output_path': P('ifc_single.dxf'), 'layout_mode': 'single_sheet', 'also_render_preview': False})
    for n in ('twin_plan', 'twin_elev', 'ifc', 'ifc_single'):
        if (not only or n in only) and os.path.exists(P(n + '.dxf')):
            run(n + '.pdf', 'publish_dwg_album', {'drawings': [{'file_path': P(n + '.dxf')}], 'output_path': P(n + '.pdf'), 'include_sheet_list': False, 'render_contact_sheet': False})
    json.dump(res, open(log, 'w'), ensure_ascii=False, indent=1)


# ---------------------------------------------------------------- measuring
def grid(form):
    """Lines of the title block from the figures of the standard: {x: [(y0, y1)...]}, {y: [(x0, x1)...]} from its lower left corner."""
    if form == 6:
        return ({**{x: (0, 15) for x in (0, 10, 20, 30, 40, 55, 65, 175, 185)}},
                {0: (0, 185), 15: (0, 185), 5: (0, 65), 10: (0, 65), 8: (175, 185)})
    top = {3: 55, 4: 55, 5: 40}[form]
    v = {0: (0, top), 65: (0, top), 185: (0, top), 40: (0, top), 55: (0, top), 20: (0, top), 10: (30 if form != 5 else 25, top), 30: (30 if form != 5 else 25, top)}
    h = {0: (0, 185), top: (0, 185), **{y: (0, 65) for y in range(5, top, 5)}}
    if form == 3:
        v.update({135: (0, 30), 150: (15, 30), 165: (15, 30)}); h.update({45: (0, 185), 30: (0, 185), 25: (135, 185), 15: (65, 185)})
        h[45] = (65, 185); h[30] = (0, 185)
    elif form == 4:
        v.update({135: (0, 40), 150: (20, 40), 165: (20, 40), 155: (15, 20)}); h.update({40: (65, 185), 35: (135, 185), 20: (135, 185), 15: (65, 185)})
    else:
        v.update({135: (0, 25), 150: (15, 25), 165: (15, 25)}); h.update({25: (65, 185), 20: (135, 185), 15: (135, 185)})
    return v, h


def covered(want, segs, tol=0.1):
    """The wanted interval is covered by the drawn collinear segments."""
    pos = want[0]
    for a, b in sorted(segs):
        if a <= pos + tol:
            pos = max(pos, b)
    return pos >= want[1] - tol


def walk(ents, doc, depth=0):
    """Flat entities in the coordinates of the layout; dimension and table blocks opened."""
    for e in ents:
        t = e.dxftype()
        if t in ('INSERT', 'DIMENSION', 'ACAD_TABLE', 'MULTILEADER', 'MLEADER', 'LEADER') and depth < 6:
            if t == 'INSERT':
                yield from (a.virtual_mtext_entity() if a.has_embedded_mtext_entity else a for a in e.attribs if not a.is_invisible)
            try:
                yield from walk([x for x in e.virtual_entities() if x.dxftype() != 'ATTDEF'], doc, depth + 1)
            except Exception as x:
                print('   cannot open', t, x)
        else:
            yield e


def text_box(e):
    """(plain text, letter height, 4 corners) measured with the font substitute of ezdxf."""
    from ezdxf import bbox
    from ezdxf.tools.text_size import mtext_size, text_size
    from ezdxf.math import Matrix44, Vec3
    if e.dxftype() == 'MTEXT':
        s = e.plain_text()
        z = mtext_size(e)
        w, h, H = z.total_width, z.total_height, e.dxf.char_height
        ap = e.dxf.get('attachment_point', 1) - 1
        x0, y1 = -w * (ap % 3) / 2, h * (ap // 3) / 2
        d = e.dxf.get('text_direction')
        rot = Vec3(d).angle_deg if d is not None and abs(Vec3(d)) > 1e-9 else e.dxf.get('rotation', 0)
        o = Vec3(e.dxf.insert)
        pts = [(x0, y1 - h), (x0 + w, y1 - h), (x0 + w, y1), (x0, y1)]
    else:
        s, H = e.plain_text(), e.dxf.height
        z = text_size(e)
        w, h = z.width, H
        al, p1, p2 = e.get_placement()
        o = Vec3(p1)
        n = al.name
        x0 = -w if n.endswith('RIGHT') else -w / 2 if n.endswith('CENTER') and True else 0
        y0 = -h if n.startswith('TOP') else -h / 2 if n.startswith('MIDDLE') else 0
        rot = e.dxf.get('rotation', 0)
        pts = [(x0, y0), (x0 + w, y0), (x0 + w, y0 + h), (x0, y0 + h)]
    m = Matrix44.z_rotate(rot * 3.141592653589793 / 180) @ Matrix44.translate(o.x, o.y, 0)
    return s, H, [(v.x, v.y) for v in m.transform_vertices([Vec3(*p) for p in pts])]


def clip(p, q, x0, y0, x1, y1):
    """Part of the segment inside the box (Liang-Barsky) or None."""
    t0, t1 = 0.0, 1.0
    dx, dy = q[0] - p[0], q[1] - p[1]
    for d, r in ((-dx, p[0] - x0), (dx, x1 - p[0]), (-dy, p[1] - y0), (dy, y1 - p[1])):
        if abs(d) < 1e-12:
            if r < 0:
                return None
        elif d < 0:
            t0 = max(t0, r / d)
        else:
            t1 = min(t1, r / d)
    return None if t0 > t1 else ((p[0] + t0 * dx, p[1] + t0 * dy), (p[0] + t1 * dx, p[1] + t1 * dy))


def overlap(a, b):
    """Depth of the overlap of two convex quads (separating axis), 0 when apart."""
    best = 1e9
    for poly in (a, b):
        for i in range(len(poly)):
            (x0, y0), (x1, y1) = poly[i], poly[(i + 1) % len(poly)]
            nx, ny = y1 - y0, x0 - x1
            n = (nx * nx + ny * ny) ** .5
            if n < 1e-9:
                continue
            pa = [(x * nx + y * ny) / n for x, y in a]
            pb = [(x * nx + y * ny) / n for x, y in b]
            best = min(best, min(max(pa), max(pb)) - max(min(pa), min(pb)))
            if best <= 0:
                return 0
    return best


def lines_of(e):
    t = e.dxftype()
    if t == 'LINE':
        return [((e.dxf.start.x, e.dxf.start.y), (e.dxf.end.x, e.dxf.end.y))]
    if t in ('LWPOLYLINE', 'POLYLINE'):
        try:
            from ezdxf.path import make_path
            v = [(p.x, p.y) for p in make_path(e).flattening(1)]
            return list(zip(v, v[1:]))
        except Exception:
            return []
    if t in ('CIRCLE', 'ARC', 'ELLIPSE', 'SPLINE'):
        try:
            v = [(p.x, p.y) for p in e.flattening(max(0.5, 1))]
            return list(zip(v, v[1:]))
        except Exception:
            return []
    return []


def check_layout(doc, lay, out):
    say = out.append
    ps = lay.dxf
    W, H = ps.get('paper_width', 0), ps.get('paper_height', 0)
    flat = list(walk([e for e in lay if e.dxftype() != 'VIEWPORT'], doc))
    texts = []
    for e in flat:
        if e.dxftype() in ('TEXT', 'MTEXT', 'ATTRIB'):
            s, h, q = text_box(e)
            if s.strip():
                texts.append((s.strip(), h, q, 'paper'))
    segs = [s for e in flat for s in lines_of(e)]
    cap = next((s for s, *_ in texts if s.startswith('Формат')), '')
    name = cap.replace('Формат', '').strip().replace('А', 'A').replace('×', 'x').replace('х', 'x')
    if name in FORMATS and sorted((round(W, 1), round(H, 1))) != sorted(map(float, FORMATS[name])):
        say(f'sheet {W}x{H}, {name} is {FORMATS[name]}')
    elif name not in FORMATS:
        say(f'no known format in the caption {cap!r}, sheet {W}x{H}')
    x0, y0, x1, y1 = 20, 5, W - 5, H - 5
    vs = lambda x: [tuple(sorted((p[1], q[1]))) for p, q in segs if abs(p[0] - x) < .06 and abs(q[0] - x) < .06]
    hs = lambda y: [tuple(sorted((p[0], q[0]))) for p, q in segs if abs(p[1] - y) < .06 and abs(q[1] - y) < .06]
    if not (covered((y0, y1), vs(x0)) and covered((y0, y1), vs(x1)) and covered((x0, x1), hs(y0)) and covered((x0, x1), hs(y1))):
        say('inner frame is not 20/5/5/5')
    ins = [e for e in lay if e.dxftype() == 'INSERT' and re.search('штамп|stamp|title', e.dxf.name, re.I)]
    form = None
    scale_txt = None
    if not ins:
        say('no title block')
    for e in ins:
        m = re.search(r'(\d)$', e.dxf.name)
        form = int(m.group(1)) if m else 0
        sx, sy = e.dxf.insert.x, e.dxf.insert.y
        if abs(sx - (W - 190)) > .1 or abs(sy - 5) > .1:
            say(f'title block at {sx:.1f},{sy:.1f}, expected {W - 190:.1f},5')
        if form in (3, 4, 5, 6):
            v, h = grid(form)
            bad = [f'x={x}' for x, r in v.items() if not covered((sy + r[0], sy + r[1]), vs(sx + x))]
            bad += [f'y={y}' for y, r in h.items() if not covered((sx + r[0], sx + r[1]), hs(sy + y))]
            own = [s for be in doc.blocks[e.dxf.name] for s in lines_of(be)]
            top = max(max(p[1], q[1]) for p, q in own)
            extra = sorted({round(p[0], 1) for p, q in own if abs(p[0] - q[0]) < .01} - {float(x) for x in v})
            if abs(top - STAMP_H[form]) > .1:
                say(f'form {form} is {top:.0f} mm high, expected {STAMP_H[form]}')
            if bad or extra:
                say(f'form {form}: missing lines {bad}, extra x {extra}')
        for a in e.attribs:
            if re.search('МАСШТАБ|SCALE', a.dxf.tag) and a.dxf.text:
                scale_txt = a.dxf.text
    stamp = (W - 190, 5, W - 5, 5 + STAMP_H.get(form, 55)) if form else None
    # viewports
    unit = {4: 1, 6: 1000, 5: 10, 1: 25.4, 2: 304.8}.get(doc.header.get('$INSUNITS', 4), 1)
    scales, vps, drawn = [], [], []
    model = None
    for vp in lay.query('VIEWPORT'):
        if vp.dxf.id == 1 or vp.dxf.get('status', 1) == 0:
            continue
        k = vp.dxf.height / vp.dxf.view_height
        den = unit / k
        scales.append(den)
        cx, cy, w, h = vp.dxf.center.x, vp.dxf.center.y, vp.dxf.width, vp.dxf.height
        box = (cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2)
        vps.append(box)
        if not any(abs(den / s - 1) < .002 for s in SCALES):
            say(f'viewport scale 1:{den:.4g} is not in GOST 2.302')
        if box[0] < x0 - .1 or box[1] < y0 - .1 or box[2] > x1 + .1 or box[3] > y1 + .1:
            say(f'viewport outside the frame {[round(b) for b in box]}')
        if stamp and box[2] > stamp[0] + .1 and box[1] < stamp[3] - .1:
            say('viewport over the title block')
        vc = vp.dxf.view_center_point
        to = lambda p: (cx + (p[0] - vc.x) * k, cy + (p[1] - vc.y) * k)
        if model is None:
            model = [e for e in walk(doc.modelspace(), doc) if doc.layers.has_entry(e.dxf.layer) is False or not doc.layers.get(e.dxf.layer).is_frozen()]
        cut = 0
        for e in model:
            if e.dxftype() in ('TEXT', 'MTEXT', 'ATTRIB'):
                s, hh, q = text_box(e)
                q = [to(p) for p in q]
                ins_ = [box[0] - .2 <= p[0] <= box[2] + .2 and box[1] - .2 <= p[1] <= box[3] + .2 for p in q]
                if s.strip() and any(ins_):
                    texts.append((s.strip(), hh * k, q, 'view'))
                    cut += not all(ins_)
            else:
                for p, q in lines_of(e):
                    c = clip(to(p), to(q), *box)
                    if c:
                        drawn.append((c, e))
        if cut:
            say(f'{cut} texts cut by the edge of the view')
    if len(vps) > 1:
        for i in range(len(vps)):
            for j in range(i):
                a, b = vps[i], vps[j]
                if min(a[2], b[2]) - max(a[0], b[0]) > .1 and min(a[3], b[3]) - max(a[1], b[1]) > .1:
                    say('two views overlap')
    if scale_txt and scales:
        m = re.match(r'([\d.,]+):([\d.,]+)', scale_txt)
        d = float(m.group(2).replace(',', '.')) / float(m.group(1).replace(',', '.')) if m else 0
        if not any(abs(d / s - 1) < .002 for s in scales):
            say(f'scale {scale_txt} in the title block, view 1:{scales[0]:.4g}')
    # texts
    small = [(round(h, 2), s[:25]) for s, h, q, w in texts if h < (2.49 if w == 'view' else 1.79)]
    if small:
        say(f'{len(small)} small letters, e.g. {sorted(small)[:3]}')
    outside = [s[:30] for s, h, q, w in texts if any(p[0] < 0 or p[1] < 0 or p[0] > W or p[1] > H for p in q)]
    if outside:
        say(f'text outside the sheet {outside[:3]}')
    cross = [s[:30] for s, h, q, w in texts if any(p[0] > x1 + .3 for p in q) or (any(p[0] < x0 - .3 for p in q) and any(p[0] > x0 + .3 for p in q))
             or any(p[1] > y1 + .3 for p in q)]
    if cross:
        say(f'text over the frame {cross[:3]}')
    hit = []
    for i in range(len(texts)):
        a = texts[i]
        for j in range(i):
            b = texts[j]
            if abs(a[2][0][0] - b[2][0][0]) > 300 or abs(a[2][0][1] - b[2][0][1]) > 300:
                continue
            d = overlap(a[2], b[2])
            if d > .3 * min(a[1], b[1]):
                hit.append((round(d, 1), a[0][:28], b[0][:28]))
    if hit:
        say(f'{len(hit)} text over text, e.g. {sorted(hit, reverse=True)[:3]}')
    lh = []
    allseg = [(s, None) for s in segs] + drawn
    for s, h, q, w in texts:
        cx = sum(p[0] for p in q) / 4; cy = sum(p[1] for p in q) / 4
        t = [(cx + (p[0] - cx) * .86, cy + (p[1] - cy) * .6) for p in q]
        bx = (min(p[0] for p in t), min(p[1] for p in t), max(p[0] for p in t), max(p[1] for p in t))
        rot = abs(q[0][1] - q[1][1]) > .1 and abs(q[0][0] - q[1][0]) > .1
        n = 0
        for sg, _ in allseg:
            if rot:
                n += overlap(t, [sg[0], sg[1], (sg[1][0] + 1e-3, sg[1][1] + 1e-3)]) > 0
            else:
                n += clip(sg[0], sg[1], *bx) is not None
        if n:
            lh.append((n, s[:30], w))
    if lh:
        say(f'{len(lh)} texts crossed by lines, e.g. {sorted(lh, reverse=True)[:4]}')
    # dimensions: the number equals the distance
    for d in doc.modelspace().query('DIMENSION'):
        try:
            v = d.get_measurement()
        except Exception:
            continue
        t = d.dxf.get('text', '')
        m = re.fullmatch(r'\s*([\d ]+(?:[.,]\d+)?)\s*', t) if t not in ('', '<>') else None
        if m and isinstance(v, float) and abs(float(m.group(1).replace(' ', '').replace(',', '.')) - v) > .6:
            say(f'dimension text {t}, distance {v:.1f}')
    return form, texts


def check_pdf(path, layouts, out):
    import pymupdf
    d = pymupdf.open(path)
    if len(d) != len(layouts):
        out.append(f'PDF has {len(d)} pages, {len(layouts)} sheets in the drawing')
    for i, (p, (name, W, H, texts)) in enumerate(zip(d, layouts)):
        w, h = p.rect.width / 72 * 25.4, p.rect.height / 72 * 25.4
        if abs(w - W) > .1 or abs(h - H) > .1:
            out.append(f'PDF page {i + 1} is {w:.2f}x{h:.2f} mm, sheet {W}x{H}')
        for f in p.get_fonts():
            if f[1] in ('n/a', '') and f[2] != 'Type3':
                out.append(f'PDF font {f[3]} is not embedded')
        pt = re.sub(r'\s+', '', p.get_text())
        lost = [s[:30] for s, *_ in texts if re.sub(r'\s+', '', s) not in pt and not re.search(r'[\u0400-\u04ff]+-$', s)]
        if lost:
            out.append(f'PDF page {i + 1}: {len(lost)} of {len(texts)} texts cannot be found, e.g. {lost[:4]}')


def check(out, only):
    import glob, ezdxf
    total = 0
    for f in sorted(glob.glob(out + '/**/*.dxf', recursive=True)):
        n = os.path.splitext(os.path.basename(f))[0]
        if only and n not in only:
            continue
        doc = ezdxf.readfile(f)
        r = []
        aud = doc.audit()
        if aud.errors:
            r.append(f'ezdxf audit: {len(aud.errors)} errors, {aud.errors[0].message[:90]}')
        ls = []
        for lay in sorted((l for l in doc.layouts if l.name != 'Model'), key=lambda l: l.dxf.get('taborder', 0)):
            if not len([e for e in lay if e.dxftype() != 'VIEWPORT']):
                continue
            o = []
            _, texts = check_layout(doc, lay, o)
            r += [f'[{lay.name}] {x}' for x in o]
            ls.append((lay.name, lay.dxf.paper_width, lay.dxf.paper_height, texts))
        if not ls:
            r.append('no sheets')
        pdf = f[:-4] + '.pdf'
        if os.path.exists(pdf):
            check_pdf(pdf, ls, r)
        total += len(r)
        print(f'{n}: {len(ls)} sheets' + (', clean' if not r else ''))
        for x in r:
            print('   ', x[:330])
    print('remarks', total)


def png(out, args):
    import pymupdf
    z = float(args[0])
    for a in args[1:]:
        n, _, pg = a.partition(':')
        d = pymupdf.open(os.path.join(out, n + '.pdf'))
        for i in ([int(pg)] if pg else range(len(d))):
            d[i].get_pixmap(matrix=pymupdf.Matrix(z, z)).save(os.path.join(out, f'{os.path.basename(n)}_{i}.png'))


if __name__ == '__main__':
    cmd, out, rest = sys.argv[1], os.path.abspath(sys.argv[2]), sys.argv[3:]
    {'make': make, 'check': check, 'png': png}[cmd](out, rest)
