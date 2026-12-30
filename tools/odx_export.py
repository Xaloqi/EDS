# SPDX-License-Identifier: GPL-2.0-only
# Copyright (c) 2026 Xaloqi
"""ODX-D 2.2.0 export generated with odxtools (codegen --odx).

Builds a PDX from the machine-readable description (codegen.build_description),
never from the YAML: the description is the master, and this is one view of it.
odxtools (MIT, https://github.com/mercedes-benz/odxtools) is an optional
dependency: tools/requirements-odx.txt. codegen imports this module only when
--odx is given.

What the PDX holds (docs/INTEGRATION_GUIDE.md §7c):
  - one DIAG-LAYER-CONTAINER with one BASE-VARIANT for the ECU;
  - the sessions and the SecurityAccess levels as STATE-CHARTs, with the
    session transitions core/uds_session.c allows;
  - DIAG-COMMs: 0x10 per session, 0x11 (01, 02, 03), 0x3E, 0x27 per level,
    0x28 (00-03) and 0x85 (01, 02), 0x14 (groupOfDTC as a value), 0x19 02 / 04 /
    06, 0x22 and 0x2E per DID, 0x2F per io_control DID and control parameter,
    0x31 per routine and sub-function. Each, except 0x10 (its STATE-TRANSITION-REFs say where a change
    can be made from, EDS#787), carries PRE-CONDITION-STATE-REFs for the sessions its
    service row allows (description `services`), narrowed by the DID's or
    routine's own min_session;
  - DOPs from each `encoding`: LINEAR (scale, offset) for numbers, TEXTTABLE
    for enums, IDENTICAL for bitfields (raw: the bit names are not in the ODX),
    ascii and bytes; a `fields` record is a STRUCTURE;
  - FUNCT-CLASSes: FaultMem (0x14, 0x19), CommCtrl (0x28), DtcSetting (0x85),
    and each DID's category on its 0x22 / 0x2E (IdentData, CurrentData,
    StoredData, SysInfo): the names the OpenSOVD CDA maps to SOVD resources;
  - the DTCs in a DTC-DOP with their text and level (from the severity), and their snapshot and
    extended-data records as ENV-DATA, keyed by DTC;
  - COMPARAM-SUBSETs, a COMPARAM-SPEC and a PROTOCOL layer written here, with
    the comparam names the OpenSOVD CDA reads (CP_CanPhysReqId,
    CP_CanRespUSDTId, CP_CanFuncReqId, CP_DoIPLogicalGatewayAddress,
    CP_DoIPLogicalFunctionalAddress, CP_UniqueRespIdTable, CP_P2Max,
    CP_P2Star) and the values from the description.

Not in it: ODX-F/C/V, ECU variants, the other services in `services`
(0x23, 0x29, 0x2A, 0x34-0x37, 0x3D), negative responses, the EDS severity
names (the level keeps their order), and the bit names of a bitfield.

It is an export generated with odxtools. Nothing here checks it against the
ODX schema (ISO 22901-1, not distributable): tests/test_odx_export.py has
odxtools read it back and decode known values.
"""

from __future__ import annotations

import io
import os
import re
import zipfile
from datetime import datetime, timezone
from typing import Any, Dict, List, Optional, Tuple

from packaging.version import Version

import odxtools
from odxtools.compumethods.compucategory import CompuCategory
from odxtools.compumethods.compuconst import CompuConst
from odxtools.compumethods.compuinternaltophys import CompuInternalToPhys
from odxtools.compumethods.compurationalcoeffs import CompuRationalCoeffs
from odxtools.compumethods.compuscale import CompuScale
from odxtools.compumethods.identicalcompumethod import IdenticalCompuMethod
from odxtools.compumethods.limit import Limit
from odxtools.compumethods.linearcompumethod import LinearCompuMethod
from odxtools.compumethods.texttablecompumethod import TexttableCompuMethod
from odxtools.comparam import Comparam
from odxtools.comparaminstance import ComparamInstance
from odxtools.comparamspec import ComparamSpec
from odxtools.comparamsubset import ComparamSubset
from odxtools.complexcomparam import ComplexComparam
from odxtools.database import Database
from odxtools.dataobjectproperty import DataObjectProperty
from odxtools.diagdatadictionaryspec import DiagDataDictionarySpec
from odxtools.diaglayercontainer import DiagLayerContainer
from odxtools.diaglayers.basevariant import BaseVariant
from odxtools.diaglayers.basevariantraw import BaseVariantRaw
from odxtools.diaglayers.diaglayertype import DiagLayerType
from odxtools.diaglayers.protocol import Protocol
from odxtools.diaglayers.protocolraw import ProtocolRaw
from odxtools.diagnostictroublecode import DiagnosticTroubleCode
from odxtools.diagservice import DiagService
from odxtools.functionalclass import FunctionalClass
from odxtools.dtcdop import DtcDop
from odxtools.encoding import Encoding
from odxtools.endofpdufield import EndOfPduField
from odxtools.environmentdata import EnvironmentData
from odxtools.environmentdatadescription import EnvironmentDataDescription
from odxtools.minmaxlengthtype import MinMaxLengthType
from odxtools.nameditemlist import NamedItemList
from odxtools.odxlink import DocType, OdxDocFragment, OdxLinkId, OdxLinkRef
from odxtools.odxtypes import DataType
from odxtools.parameters.codedconstparameter import CodedConstParameter
from odxtools.parameters.matchingrequestparameter import MatchingRequestParameter
from odxtools.parameters.valueparameter import ValueParameter
from odxtools.parentref import ParentRef
from odxtools.physicaltype import PhysicalType
from odxtools.preconditionstateref import PreConditionStateRef
from odxtools.protstack import ProtStack
from odxtools.request import Request
from odxtools.response import Response, ResponseType
from odxtools.standardizationlevel import StandardizationLevel
from odxtools.standardlengthtype import StandardLengthType
from odxtools.state import State
from odxtools.statechart import StateChart
from odxtools.statetransition import StateTransition
from odxtools.statetransitionref import StateTransitionRef
from odxtools.structure import Structure
from odxtools.termination import Termination
from odxtools.text import Text
from odxtools.unit import Unit
from odxtools.unitspec import UnitSpec
from odxtools.usage import Usage

#: The odxtools major version this module is written against
#: (tools/requirements-odx.txt pins the same).
ODXTOOLS_MAJOR = 11

ODX_VERSION = "2.2.0"

# Session state names, in 0x10 sub-function order.
_SESSION_STATE = {"default": "Default", "programming": "Programming",
                  "extended": "Extended", "safety_system": "SafetySystem"}
_SESSION_ID = {"default": 0x01, "programming": 0x02, "extended": 0x03, "safety_system": 0x04}
# core/uds_safety.c SESSION_ORDINAL_*: a DID or routine is available when the
# active session's ordinal is at least its min_session's.
_SESSION_ORDINAL = {"default": 1, "programming": 2, "extended": 3, "safety_system": 4}

# core/uds_session.c session_validate_transition(): any -> default; default ->
# programming / extended / safety_system; extended -> programming / extended;
# programming -> programming. Everything else is refused.
_SESSION_TRANSITIONS = [
    ("default", "default"), ("programming", "default"), ("extended", "default"),
    ("safety_system", "default"),
    ("default", "programming"), ("default", "extended"), ("default", "safety_system"),
    ("extended", "programming"), ("extended", "extended"), ("programming", "programming"),
]

# CommunicationControl controlTypes core/uds_services/service_0x28.c accepts.
_COMM_CONTROL_TYPES = [(0x00, "EnableRxAndEnableTx"), (0x01, "EnableRxAndDisableTx"),
                       (0x02, "DisableRxAndEnableTx"), (0x03, "DisableRxAndDisableTx")]

# inputOutputControlParameters core/uds_services/service_0x2F.c accepts.
_IO_CONTROL_PARAMETERS = [(0x00, "ReturnControlToECU"), (0x01, "ResetToDefault"),
                          (0x02, "FreezeCurrentState"), (0x03, "ShortTermAdjustment")]

# ECUReset sub-functions core/uds_services/service_0x11.c accepts.
_RESET_TYPES = [(0x01, "HardReset"), (0x02, "KeyOffOnReset"), (0x03, "SoftReset")]

_DTC_STATUS_BITS = ["testFailed", "testFailedThisOperationCycle", "pendingDTC", "confirmedDTC",
                    "testNotCompletedSinceLastClear", "testFailedSinceLastClear",
                    "testNotCompletedThisOperationCycle", "warningIndicatorRequested"]

# Description DTC severity -> ODX DTC LEVEL. ISO 17978-3 gives a classic ECU's
# fault severity as the ODX level, lower = more severe; the four EDS severities
# (ISO 14229-1 DTCSeverity) in that order.
_DTC_LEVEL = {"check_immediately": 1, "check_at_next_halt": 2,
              "maintenance_only": 3, "none": 4}

# Description DID category (ISO 17978-3 Table 70 names) -> FUNCT-CLASS
# SHORT-NAME on its 0x22 / 0x2E services.
_FUNCT_CLASS = {"identData": "IdentData", "currentData": "CurrentData",
                "storedData": "StoredData", "sysInfo": "SysInfo"}

_INT_TYPES = {"uint8": (DataType.A_UINT32, 8), "uint16": (DataType.A_UINT32, 16),
              "uint32": (DataType.A_UINT32, 32), "int8": (DataType.A_INT32, 8),
              "int16": (DataType.A_INT32, 16), "int32": (DataType.A_INT32, 32)}


def check_odxtools_version() -> Optional[str]:
    """None when the installed odxtools is the major version this module wants."""
    have = Version(odxtools.__version__)
    if have.major != ODXTOOLS_MAJOR:
        return (f"odxtools {have} is installed; codegen --odx is written against "
                f"{ODXTOOLS_MAJOR}.x. Install it with: pip install -r tools/requirements-odx.txt")
    return None


def short_name(text: str) -> str:
    """An ODX SHORT-NAME: letters, digits and underscores, not starting with a digit."""
    name = re.sub(r"[^A-Za-z0-9_]", "_", text)
    return name if re.match(r"[A-Za-z_]", name) else "_" + name


class _Ids:
    """OdxLinkIds and refs inside one ODX document."""

    def __init__(self, doc_name: str, doc_type: DocType) -> None:
        self.frags = (OdxDocFragment(doc_name, doc_type),)

    def id(self, local: str) -> OdxLinkId:
        return OdxLinkId(local_id=local, doc_fragments=self.frags)


def _ref(link: OdxLinkId) -> OdxLinkRef:
    return OdxLinkRef.from_id(link)


def _uint(bits: int) -> StandardLengthType:
    return StandardLengthType(base_data_type=DataType.A_UINT32, bit_length=bits)


def _const(name: str, pos: int, value: int, bits: int = 8, semantic: str = "SERVICE-ID") -> CodedConstParameter:
    return CodedConstParameter(short_name=name, semantic=semantic, byte_position=pos,
                               coded_value_raw=str(value), diag_coded_type=_uint(bits))


def _match(name: str, pos: int, length: int, req_pos: int,
           semantic: str = "DATA") -> MatchingRequestParameter:
    return MatchingRequestParameter(short_name=name, semantic=semantic, byte_position=pos,
                                    request_byte_position=req_pos, byte_length=length)


def _sub(name: str) -> MatchingRequestParameter:
    """The echo of a sub-function (byte 1). Not DATA: the OpenSOVD CDA starts a
    response's raw payload at the lowest DATA parameter, so a DATA echo shifts
    every offset it computes from the raw bytes (the 0x19 02 status, the 0x27
    seed) by one (EDS#788)."""
    return _match(name, 1, 1, 1, semantic="SUBFUNCTION")


def _value(name: str, pos: Optional[int], dop: Any, bit: Optional[int] = None) -> ValueParameter:
    return ValueParameter(short_name=name, semantic="DATA", byte_position=pos,
                          bit_position=bit, dop_ref=_ref(dop.odx_id))


class _Builder:
    """One ECU's BASE-VARIANT, built from its description."""

    def __init__(self, desc: Dict[str, Any]) -> None:
        self.desc = desc
        self.ecu = short_name(desc["ecu"]["name"])
        self.ids = _Ids(self.ecu, DocType.CONTAINER)
        self.dlr = BaseVariantRaw(
            odx_id=self.ids.id(f"BV.{self.ecu}"),
            short_name=self.ecu,
            long_name=desc["ecu"]["name"],
            variant_type=DiagLayerType.BASE_VARIANT,
            diag_data_dictionary_spec=DiagDataDictionarySpec(),
        )
        # EDS#788: the one class the CDA looks a service up by (0x14 by "faultmem").
        self.fault_mem = FunctionalClass(odx_id=self.ids.id(f"BV.{self.ecu}.FC.FaultMem"),
                                         short_name="FaultMem")
        self.dlr.functional_classes.append(self.fault_mem)
        self.classes: Dict[str, FunctionalClass] = {"FaultMem": self.fault_mem}
        self.dds = self.dlr.diag_data_dictionary_spec
        self.units: Dict[str, Unit] = {}
        self.sessions = [s["name"] for s in desc["sessions"]]
        self.levels = [lvl["level"] for lvl in desc["security_levels"]]
        self.services = {int(s["sid"], 16): s for s in desc.get("services", [])}

    # ── helpers ─────────────────────────────────────────────────────────────

    def bv_id(self, local: str) -> OdxLinkId:
        return self.ids.id(f"BV.{self.ecu}.{local}")

    def add_dop(self, dop: DataObjectProperty) -> DataObjectProperty:
        for have in self.dds.data_object_props:
            if have.short_name == dop.short_name:
                return have
        self.dds.data_object_props.append(dop)
        return dop

    def unit(self, text: str) -> Unit:
        if text not in self.units:
            name = "UNIT_" + short_name(text)
            self.units[text] = Unit(odx_id=self.bv_id(f"UNIT.{name}"), short_name=name,
                                    display_name=text)
        return self.units[text]

    def raw_dop(self, bits: int) -> DataObjectProperty:
        name = f"IDENTICAL_UINT_{bits}"
        return self.add_dop(DataObjectProperty(
            odx_id=self.bv_id(f"DOP.{name}"), short_name=name,
            compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                              physical_type=DataType.A_UINT32,
                                              internal_type=DataType.A_UINT32),
            diag_coded_type=_uint(bits),
            physical_type=PhysicalType(base_data_type=DataType.A_UINT32)))

    def bytes_dop(self, length: Optional[int]) -> DataObjectProperty:
        name = f"BYTES_{length}" if length else "BYTES_END_OF_PDU"
        coded = (StandardLengthType(base_data_type=DataType.A_BYTEFIELD, bit_length=8 * length)
                 if length else
                 MinMaxLengthType(base_data_type=DataType.A_BYTEFIELD, min_length=0,
                                  termination=Termination.END_OF_PDU))
        return self.add_dop(DataObjectProperty(
            odx_id=self.bv_id(f"DOP.{name}"), short_name=name,
            compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                              physical_type=DataType.A_BYTEFIELD,
                                              internal_type=DataType.A_BYTEFIELD),
            diag_coded_type=coded,
            physical_type=PhysicalType(base_data_type=DataType.A_BYTEFIELD)))

    def texttable_dop(self, name: str, bits: int, values: List[Tuple[int, str]]) -> DataObjectProperty:
        scales = [CompuScale(
            lower_limit=Limit(value_raw=str(raw), value_type=DataType.A_UINT32),
            upper_limit=Limit(value_raw=str(raw), value_type=DataType.A_UINT32),
            compu_const=CompuConst(vt=text, data_type=DataType.A_UNICODE2STRING),
            domain_type=DataType.A_UINT32, range_type=DataType.A_UNICODE2STRING)
            for raw, text in values]
        return self.add_dop(DataObjectProperty(
            odx_id=self.bv_id(f"DOP.{name}"), short_name=name,
            compu_method=TexttableCompuMethod(
                category=CompuCategory.TEXTTABLE,
                compu_internal_to_phys=CompuInternalToPhys(compu_scales=scales),
                physical_type=DataType.A_UNICODE2STRING, internal_type=DataType.A_UINT32),
            diag_coded_type=_uint(bits),
            physical_type=PhysicalType(base_data_type=DataType.A_UNICODE2STRING)))

    def encoding_dop(self, name: str, enc: Dict[str, Any]) -> Any:
        """The DOP (or STRUCTURE, for `fields`) of one description encoding."""
        if "fields" in enc:
            for have in self.dds.structures:   # [EDS#875] 0x22 and a DTC record share it
                if have.short_name == f"STRUCT_{name}":
                    return have
            params = []
            for field in enc["fields"]:
                dop = self.encoding_dop(f"{name}_{short_name(field['name'])}", field)
                params.append(_value(short_name(field["name"]), field["byte_offset"], dop))
            struct = Structure(odx_id=self.bv_id(f"STRUCT.{name}"), short_name=f"STRUCT_{name}",
                               byte_size=enc["length"], parameters=NamedItemList(params))
            self.dds.structures.append(struct)
            return struct
        etype, length = enc["type"], enc["length"]
        little = enc.get("byte_order") == "little"
        if etype == "ascii":
            return self.add_dop(DataObjectProperty(
                odx_id=self.bv_id(f"DOP.ASCII_{length}"), short_name=f"ASCII_{length}",
                compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                                  physical_type=DataType.A_UNICODE2STRING,
                                                  internal_type=DataType.A_UNICODE2STRING),
                diag_coded_type=StandardLengthType(base_data_type=DataType.A_ASCIISTRING,
                                                   base_type_encoding=Encoding.ISO_8859_1,
                                                   bit_length=8 * length),
                physical_type=PhysicalType(base_data_type=DataType.A_UNICODE2STRING)))
        if etype == "bytes":
            return self.bytes_dop(length)
        if etype == "bitfield":
            # Raw: ODX has no cheap per-bit naming for one value, and the
            # description keeps the names (docs §7c).
            dop = self.raw_dop(8 * length)
            if little and length > 1:
                return self._little(dop)
            return dop
        if etype == "enum":
            dop = self.texttable_dop(f"DOP_{name}", 8 * length,
                                     [(v["value"], v["name"]) for v in enc["values"]])
            return self._little(dop) if little and length > 1 else dop
        # numbers: LINEAR, physical = raw * scale + offset
        scale, offset = enc.get("scale", 1), enc.get("offset", 0)
        if etype == "float32":
            internal, coded = DataType.A_FLOAT32, StandardLengthType(
                base_data_type=DataType.A_FLOAT32, bit_length=32,
                is_highlow_byte_order_raw=False if little else None)
        else:
            internal, bits = _INT_TYPES[etype]
            coded = StandardLengthType(base_data_type=internal, bit_length=bits,
                                       is_highlow_byte_order_raw=False if little else None)
        whole = all(float(x).is_integer() for x in (scale, offset)) and internal != DataType.A_FLOAT32
        physical = DataType.A_INT32 if whole else DataType.A_FLOAT64
        coeffs = CompuRationalCoeffs(value_type=physical, numerators=[offset, scale], denominators=[1])
        compu = LinearCompuMethod(
            category=CompuCategory.LINEAR,
            compu_internal_to_phys=CompuInternalToPhys(compu_scales=[CompuScale(
                compu_rational_coeffs=coeffs, domain_type=internal, range_type=physical)]),
            physical_type=physical, internal_type=internal)
        unit_ref = _ref(self.unit(enc["unit"]).odx_id) if enc.get("unit") else None
        return self.add_dop(DataObjectProperty(
            odx_id=self.bv_id(f"DOP.DOP_{name}"), short_name=f"DOP_{name}",
            compu_method=compu, diag_coded_type=coded,
            physical_type=PhysicalType(base_data_type=physical), unit_ref=unit_ref))

    def _little(self, dop: DataObjectProperty) -> DataObjectProperty:
        name = dop.short_name + "_LE"
        coded = StandardLengthType(base_data_type=dop.diag_coded_type.base_data_type,
                                   bit_length=dop.diag_coded_type.bit_length,
                                   is_highlow_byte_order_raw=False)
        return self.add_dop(DataObjectProperty(
            odx_id=self.bv_id(f"DOP.{name}"), short_name=name, compu_method=dop.compu_method,
            diag_coded_type=coded, physical_type=dop.physical_type))

    def functional_class(self, name: str) -> FunctionalClass:
        """The FUNCT-CLASS `name`, added on first use."""
        if name not in self.classes:
            self.classes[name] = FunctionalClass(odx_id=self.bv_id(f"FC.{name}"), short_name=name)
            self.dlr.functional_classes.append(self.classes[name])
        return self.classes[name]

    # ── state charts ───────────────────────────────────────────────────────

    def state_charts(self) -> None:
        sc_id = self.bv_id("SC.Session")
        names = [_SESSION_STATE[s] for s in self.sessions]
        self.dlr.state_charts.append(StateChart(
            odx_id=sc_id, short_name="Session", semantic="SESSION", start_state_snref="Default",
            states=NamedItemList([State(odx_id=self.bv_id(f"SC.Session.ST.{n}"), short_name=n)
                                  for n in names]),
            state_transitions=[StateTransition(
                odx_id=self.bv_id(f"SC.Session.STT.{_SESSION_STATE[a]}_{_SESSION_STATE[b]}"),
                short_name=f"{_SESSION_STATE[a]}_{_SESSION_STATE[b]}",
                source_snref=_SESSION_STATE[a], target_snref=_SESSION_STATE[b])
                for a, b in _SESSION_TRANSITIONS if a in self.sessions and b in self.sessions]))
        if not self.levels:
            return
        states = ["Locked"] + [f"Level_{lvl}" for lvl in self.levels]
        transitions = []
        for lvl in self.levels:
            transitions += [("Locked", f"Level_{lvl}"), (f"Level_{lvl}", "Locked")]
        self.dlr.state_charts.append(StateChart(
            odx_id=self.bv_id("SC.SecurityAccess"), short_name="SecurityAccess",
            semantic="SECURITY", start_state_snref="Locked",
            states=NamedItemList([State(odx_id=self.bv_id(f"SC.SecurityAccess.ST.{n}"), short_name=n)
                                  for n in states]),
            state_transitions=[StateTransition(
                odx_id=self.bv_id(f"SC.SecurityAccess.STT.{a}_{b}"), short_name=f"{a}_{b}",
                source_snref=a, target_snref=b) for a, b in transitions]))

    def _state_ref(self, chart: str, state: str) -> PreConditionStateRef:
        link = self.bv_id(f"SC.{chart}.ST.{state}")
        return PreConditionStateRef(ref_id=link.local_id, ref_docs=link.doc_fragments)

    def _transition_ref(self, chart: str, name: str) -> StateTransitionRef:
        link = self.bv_id(f"SC.{chart}.STT.{name}")
        return StateTransitionRef(ref_id=link.local_id, ref_docs=link.doc_fragments)

    def preconditions(self, sid: int, min_session: str = "default",
                      level: int = 0) -> List[PreConditionStateRef]:
        """PRE-CONDITION-STATE-REFs: the sessions the service row allows whose
        ordinal is at least min_session's (none when that is every session),
        and the SecurityAccess state when a level is needed (the higher of the
        row's and the item's)."""
        row = self.services.get(sid)
        allowed = row["sessions"] if row else self.sessions
        sessions = [s for s in allowed if s in self.sessions
                    and _SESSION_ORDINAL[s] >= _SESSION_ORDINAL[min_session]]
        refs = []
        if set(sessions) != set(self.sessions):
            refs += [self._state_ref("Session", _SESSION_STATE[s]) for s in sessions]
        need = max(level, row["security_level"] if row else 0)
        if need and need in self.levels:
            refs.append(self._state_ref("SecurityAccess", f"Level_{need}"))
        return refs

    # ── services ───────────────────────────────────────────────────────────

    def service(self, name: str, req_params: list, resp_params: Optional[list],
                semantic: Optional[str], pre: Optional[list] = None,
                transitions: Optional[list] = None, fault_mem: bool = False,
                funct_class: Optional[str] = None) -> None:
        req = Request(odx_id=self.bv_id(f"RQ.RQ_{name}"), short_name=f"RQ_{name}",
                      parameters=NamedItemList(req_params))
        self.dlr.requests.append(req)
        pos = []
        if resp_params is not None:
            resp = Response(response_type=ResponseType.POSITIVE, odx_id=self.bv_id(f"PR.PR_{name}"),
                            short_name=f"PR_{name}", parameters=NamedItemList(resp_params))
            self.dlr.positive_responses.append(resp)
            pos = [_ref(resp.odx_id)]
        self.dlr.diag_comms_raw.append(DiagService(
            odx_id=self.bv_id(f"DC.{name}"), short_name=name, semantic=semantic,
            request_ref=_ref(req.odx_id), pos_response_refs=pos,
            pre_condition_state_refs=pre or [], state_transition_refs=transitions or [],
            functional_class_refs=[_ref(self.functional_class(fc).odx_id)
                                   for fc in ([funct_class] if funct_class else
                                              ["FaultMem"] if fault_mem else [])]))

    def session_services(self) -> None:
        p2 = self.add_dop(DataObjectProperty(
            odx_id=self.bv_id("DOP.P2ServerMax_ms"), short_name="P2ServerMax_ms",
            compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                              physical_type=DataType.A_UINT32,
                                              internal_type=DataType.A_UINT32),
            diag_coded_type=_uint(16), physical_type=PhysicalType(base_data_type=DataType.A_UINT32),
            unit_ref=_ref(self.unit("ms").odx_id)))
        p2star = self.add_dop(DataObjectProperty(
            odx_id=self.bv_id("DOP.P2StarServerMax_ms"), short_name="P2StarServerMax_ms",
            compu_method=LinearCompuMethod(
                category=CompuCategory.LINEAR,
                compu_internal_to_phys=CompuInternalToPhys(compu_scales=[CompuScale(
                    compu_rational_coeffs=CompuRationalCoeffs(
                        value_type=DataType.A_UINT32, numerators=[0, 10], denominators=[1]),
                    domain_type=DataType.A_UINT32, range_type=DataType.A_UINT32)]),
                physical_type=DataType.A_UINT32, internal_type=DataType.A_UINT32),
            diag_coded_type=_uint(16), physical_type=PhysicalType(base_data_type=DataType.A_UINT32),
            unit_ref=_ref(self.unit("ms").odx_id)))
        for session in self.sessions:
            state = _SESSION_STATE[session]
            sources = [a for a, b in _SESSION_TRANSITIONS if b == session and a in self.sessions]
            self.service(
                f"{state}_Start",
                [_const("SID_RQ", 0, 0x10), _const("SessionType", 1, _SESSION_ID[session], semantic="SUBFUNCTION")],
                [_const("SID_PR", 0, 0x50), _sub("SessionType"),
                 _value("P2ServerMax", 2, p2), _value("P2StarServerMax", 4, p2star)],
                "SESSION",
                # EDS#787: no preconditions here. The transitions carry the source
                # states, and the CDA treats a transition source of a service that
                # also has preconditions as an allowed security state too.
                pre=[],
                transitions=[self._transition_ref("Session", f"{_SESSION_STATE[s]}_{state}")
                             for s in sources])

    def misc_services(self) -> None:
        for sub, name in _RESET_TYPES:
            self.service(f"ECUReset_{name}",
                         [_const("SID_RQ", 0, 0x11), _const("ResetType", 1, sub, semantic="SUBFUNCTION")],
                         [_const("SID_PR", 0, 0x51), _sub("ResetType")],
                         "ECU-RESET", pre=self.preconditions(0x11))
        self.service("TesterPresent",
                     [_const("SID_RQ", 0, 0x3E), _const("ZeroSubFunction", 1, 0x00, semantic="SUBFUNCTION")],
                     [_const("SID_PR", 0, 0x7E), _sub("ZeroSubFunction")],
                     "TESTERPRESENT", pre=self.preconditions(0x3E))
        seed_key = self.bytes_dop(None)
        for lvl in self.levels:
            self.service(f"SecurityAccess_RequestSeed_Level_{lvl}",
                         [_const("SID_RQ", 0, 0x27), _const("SecurityAccessType", 1, lvl, semantic="SUBFUNCTION")],
                         [_const("SID_PR", 0, 0x67), _sub("SecurityAccessType"),
                          _value("SecuritySeed", 2, seed_key)],
                         "SECURITY", pre=self.preconditions(0x27))
            self.service(f"SecurityAccess_SendKey_Level_{lvl}",
                         [_const("SID_RQ", 0, 0x27), _const("SecurityAccessType", 1, lvl + 1, semantic="SUBFUNCTION"),
                          _value("SecurityKey", 2, seed_key)],
                         [_const("SID_PR", 0, 0x67), _sub("SecurityAccessType")],
                         "SECURITY", pre=self.preconditions(0x27),
                         transitions=[self._transition_ref("SecurityAccess", f"Locked_Level_{lvl}")])

    def mode_services(self) -> None:
        """0x28 and 0x85, when the ECU serves them (a `services` row): the
        `commctrl` and `dtcsetting` modes of a SOVD server's adapter (ISO
        17978-3 clause 8). Names and classes as the OpenSOVD CDA looks them up:
        a mode value matches the start of the short name, after the CDA's
        default prefix DTC_Setting_Mode_ for 0x85."""
        if 0x28 in self.services:
            for sub, label in _COMM_CONTROL_TYPES:
                # communicationType 0x01: normal communication messages.
                self.service(f"{label}_Control",
                             [_const("SID_RQ", 0, 0x28), _const("ControlType", 1, sub, semantic="SUBFUNCTION"),
                              _const("CommunicationType", 2, 0x01, semantic="DATA")],
                             [_const("SID_PR", 0, 0x68), _sub("ControlType")],
                             None, pre=self.preconditions(0x28), funct_class="CommCtrl")
        if 0x85 in self.services:
            for sub, label in ((0x01, "On"), (0x02, "Off")):
                self.service(f"DTC_Setting_Mode_{label}",
                             [_const("SID_RQ", 0, 0x85), _const("DTCSettingType", 1, sub, semantic="SUBFUNCTION")],
                             [_const("SID_PR", 0, 0xC5), _sub("DTCSettingType")],
                             None, pre=self.preconditions(0x85), funct_class="DtcSetting")

    # ── data identifiers ───────────────────────────────────────────────────

    def did_services(self) -> None:
        for did in self.desc["dids"]:
            name = short_name(did["name"])
            ident = int(did["id"], 16)
            dop = (self.encoding_dop(name, did["encoding"]) if "encoding" in did
                   else self.bytes_dop(did["length"]))
            # The description's data category as a FUNCT-CLASS (IdentData,
            # CurrentData, ...): a SOVD server's adapter maps it to a /data
            # category (docs/INTEGRATION_GUIDE.md §7c.4).
            fc = _FUNCT_CLASS[did["category"]] if "category" in did else None
            if "read" in did["access"]:
                self.service(f"{name}_Read",
                             [_const("SID_RQ", 0, 0x22), _const("DID_RQ", 1, ident, 16, "ID")],
                             [_const("SID_PR", 0, 0x62), _match("DID_PR", 1, 2, 1),
                              _value(name, 3, dop)],
                             "DATA", pre=self.preconditions(0x22, did["min_session"],
                                                            did.get("read_security_level", 0)),
                             funct_class=fc)
            if "write" in did["access"]:
                self.service(f"{name}_Write",
                             [_const("SID_RQ", 0, 0x2E), _const("DID_RQ", 1, ident, 16, "ID"),
                              _value(name, 3, dop)],
                             [_const("SID_PR", 0, 0x6E), _match("DID_PR", 1, 2, 1)],
                             "DATA", pre=self.preconditions(0x2E, did["min_session"],
                                                            did.get("write_security_level", 0)),
                             funct_class=fc)

    def io_control_services(self) -> None:
        """0x2F per `io_control` DID, one service per inputOutputControlParameter
        core/uds_services/service_0x2F.c accepts: the I/O-control operations of
        a SOVD server's adapter (ISO 17978-3 Table 178). shortTermAdjustment
        carries the DID's value; the controlStatusRecord is what the
        application's callback writes (0 to data_length bytes), so raw bytes."""
        if 0x2F not in self.services:
            return
        status = self.bytes_dop(None)
        for did in self.desc["dids"]:
            if "io_control" not in did:
                continue
            name = short_name(did["name"])
            ident = int(did["id"], 16)
            pre = self.preconditions(0x2F, did["min_session"], did["io_control"]["security_level"])
            for iocp, label in _IO_CONTROL_PARAMETERS:
                req = [_const("SID_RQ", 0, 0x2F), _const("DID_RQ", 1, ident, 16, "ID"),
                       _const("ControlParameter", 3, iocp, semantic="DATA")]
                if iocp == 0x03:
                    dop = (self.encoding_dop(name, did["encoding"]) if "encoding" in did
                           else self.bytes_dop(did["length"]))
                    req.append(_value("ControlState", 4, dop))
                self.service(f"{name}_{label}", req,
                             [_const("SID_PR", 0, 0x6F), _match("DID_PR", 1, 2, 1),
                              _match("ControlParameter", 3, 1, 3),
                              _value("ControlStatusRecord", 4, status)],
                             None, pre=pre)

    # ── routines ───────────────────────────────────────────────────────────

    def routine_services(self) -> None:
        subs = {"start": (0x01, "Start"), "stop": (0x02, "Stop"), "results": (0x03, "RequestResults")}
        info = self.bytes_dop(None)
        for routine in self.desc["routines"]:
            name = short_name(routine["name"])
            rid = int(routine["id"], 16)
            pre = self.preconditions(0x31, routine["min_session"], routine["security_level"])
            for support in routine["support"]:
                sub, label = subs[support]
                req = [_const("SID_RQ", 0, 0x31), _const("RoutineControlType", 1, sub, semantic="SUBFUNCTION"),
                       _const("RoutineIdentifier", 2, rid, 16, "ID")]
                if support == "start" and routine.get("parameters"):
                    struct = self.encoding_dop(f"{name}_Parameters",
                                               {"fields": routine["parameters"],
                                                "length": _fields_length(routine["parameters"])})
                    req.append(_value("RoutineControlOptionRecord", 4, struct))
                resp = [_const("SID_PR", 0, 0x71), _sub("RoutineControlType"),
                        _match("RoutineIdentifier", 2, 2, 2)]
                if support == "results" and routine.get("results"):
                    struct = self.encoding_dop(f"{name}_Results",
                                               {"fields": routine["results"],
                                                "length": _fields_length(routine["results"])})
                    resp.append(_value("RoutineStatusRecord", 4, struct))
                else:
                    resp.append(_value("RoutineStatusRecord", 4, info))
                self.service(f"{name}_{label}", req, resp, "ROUTINE", pre=pre)

    # ── DTCs ───────────────────────────────────────────────────────────────

    def dtc_services(self) -> None:
        bit = self.texttable_dop("TrueFalse", 1, [(0, "false"), (1, "true")])
        dtcs = []
        for dtc in self.desc["dtcs"]:
            code = int(dtc["code"], 16)
            text = dtc.get("text") or dtc.get("description") or dtc["code"]
            dtcs.append(DiagnosticTroubleCode(
                odx_id=self.bv_id(f"DTC.DTC_{dtc['code'][2:]}"), short_name=f"DTC_{dtc['code'][2:]}",
                trouble_code=code, text=Text(text=text),
                level=_DTC_LEVEL.get(dtc.get("severity", ""))))
        # ODX 2.2 does not allow a DTC-DOP with no DTCs (#783). An ECU with none
        # still answers 0x19 (an empty list), so its DTC is a plain 24-bit value.
        dtc_dop: Any
        if dtcs:
            dtc_dop = DtcDop(
                odx_id=self.bv_id("DOP.DTC"), short_name="DTC",
                compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                                  physical_type=DataType.A_UINT32,
                                                  internal_type=DataType.A_UINT32),
                diag_coded_type=_uint(24), physical_type=PhysicalType(base_data_type=DataType.A_UINT32),
                dtcs_raw=dtcs)
            self.dds.dtc_dops.append(dtc_dop)
        else:
            dtc_dop = self.raw_dop(24)

        def status(pos: int) -> list:
            return [_value(b, pos, bit, i) for i, b in enumerate(_DTC_STATUS_BITS)]

        record = Structure(odx_id=self.bv_id("STRUCT.DTCAndStatusRecord"), short_name="DTCAndStatusRecord",
                           parameters=NamedItemList([_value("DTC", 0, dtc_dop), *status(3)]))
        self.dds.structures.append(record)
        records = EndOfPduField(odx_id=self.bv_id("EOPF.DTCAndStatusRecords"), short_name="DTCAndStatusRecords",
                                structure_ref=_ref(record.odx_id))
        self.dds.end_of_pdu_fields.append(records)
        mask = self.raw_dop(8)
        pre19 = self.preconditions(0x19)
        self.service("ReportDTCByStatusMask",
                     [_const("SID_RQ", 0, 0x19), _const("ReportType", 1, 0x02, semantic="SUBFUNCTION"),
                      _value("DTCStatusMask", 2, mask)],
                     [_const("SID_PR", 0, 0x59), _sub("ReportType"),
                      _value("DTCStatusAvailabilityMask", 2, mask), _value("DTCAndStatusRecords", 3, records)],
                     "FAULTREAD", pre=pre19, fault_mem=True)

        snap_desc = self._env_data_desc("Snapshot", "snapshots", snapshot=True)
        ext_desc = self._env_data_desc("ExtendedData", "extended_data", snapshot=False)
        for sub, label, desc in ((0x04, "ReportDTCSnapshotRecordByDTCNumber", snap_desc),
                                 (0x06, "ReportDTCExtDataRecordByDTCNumber", ext_desc)):
            resp = [_const("SID_PR", 0, 0x59), _sub("ReportType"),
                    _value("DTCRecord", 2, dtc_dop), *status(5)]
            if desc is not None:
                resp.append(_value("Records", 6, desc))
            self.service(label,
                         [_const("SID_RQ", 0, 0x19), _const("ReportType", 1, sub, semantic="SUBFUNCTION"),
                          _value("DTCMaskRecord", 2, dtc_dop),
                          _value("RecordNumber", 5, mask)],
                         resp, "FAULTREAD", pre=pre19, fault_mem=True)

        # groupOfDTC as a value: 0xFFFFFF clears every DTC, a DTC's code that one
        # (core/uds_services/service_0x14.c), anything else is NRC 0x31. A raw
        # 24-bit value, not the DTC-DOP: 0xFFFFFF is not a DTC.
        self.service("ClearDiagnosticInformation",
                     [_const("SID_RQ", 0, 0x14), _value("GroupOfDTC", 1, self.raw_dop(24))],
                     [_const("SID_PR", 0, 0x54)], "FAULTCLEAR", pre=self.preconditions(0x14), fault_mem=True)

    def _env_data_desc(self, label: str, key: str, snapshot: bool) -> Optional[EnvironmentDataDescription]:
        """ENV-DATA per DTC: what 0x19 0x04 / 0x06 with record 0xFF answer after
        the DTC and its status. Same records -> one ENV-DATA for all those DTCs."""
        groups: Dict[str, Tuple[list, List[int]]] = {}
        dids = {d["id"]: d for d in self.desc["dids"]}
        for dtc in self.desc["dtcs"]:
            recs = dtc[key]
            if not recs:
                continue
            sig = repr(recs)
            if sig not in groups:
                groups[sig] = (recs, [])
            groups[sig][1].append(int(dtc["code"], 16))
        if not groups:
            return None
        env_datas = []
        for n, (recs, codes) in enumerate(groups.values()):
            params, pos = [], 0
            for rec in recs:
                rn = int(rec["record_number"], 16)
                params.append(_const(f"RecordNumber_{rn:02X}", pos, rn, semantic="DATA"))
                pos += 1
                if snapshot:
                    params.append(_const(f"NumberOfIdentifiers_{rn:02X}", pos, len(rec["dids"]), semantic="DATA"))
                    pos += 1
                    for did_id in rec["dids"]:
                        did = dids[did_id]
                        params.append(_const(f"DID_{did_id[2:]}_{rn:02X}", pos, int(did_id, 16), 16, "ID"))
                        pos += 2
                        dop = (self.encoding_dop(short_name(did["name"]), did["encoding"])
                               if "encoding" in did else self.bytes_dop(did["length"]))
                        params.append(_value(f"{short_name(did['name'])}_{rn:02X}", pos, dop))
                        pos += did["length"]
                else:
                    params.append(_value(f"{short_name(rec['content'])}_{rn:02X}", pos,
                                         self.raw_dop(8 * rec["length"]) if rec["length"] <= 4
                                         else self.bytes_dop(rec["length"])))
                    pos += rec["length"]
            env_datas.append(EnvironmentData(
                odx_id=self.bv_id(f"ENV.{label}_{n}"), short_name=f"{label}_{n}",
                parameters=NamedItemList(params), dtc_values=sorted(codes)))
        # ODX 2.2: the ENV-DATAs sit in the data dictionary and the
        # ENV-DATA-DESC refers to them (2.0 nested them).
        for env in env_datas:
            self.dds.env_datas.append(env)
        desc = EnvironmentDataDescription(
            odx_id=self.bv_id(f"EDD.{label}"), short_name=f"{label}Records",
            param_snref="DTCRecord", env_data_refs=[_ref(e.odx_id) for e in env_datas])
        self.dds.env_data_descs.append(desc)
        return desc

    # ── assemble ───────────────────────────────────────────────────────────

    def build(self, comparams: List[ComparamInstance], protocols: List[str]) -> BaseVariantRaw:
        self.state_charts()
        self.session_services()
        self.misc_services()
        self.mode_services()
        self.did_services()
        self.io_control_services()
        self.routine_services()
        self.dtc_services()
        if self.units:
            self.dds.unit_spec = UnitSpec(units=NamedItemList(sorted(self.units.values(),
                                                                     key=lambda u: u.short_name)))
        self.dlr.comparam_refs = comparams
        self.dlr.parent_refs = [ParentRef(layer_ref=OdxLinkRef(
            ref_id=f"PROTO.{p}", ref_docs=(OdxDocFragment(_PROTOCOL_DOC, DocType.CONTAINER),)))
            for p in protocols]
        return self.dlr


def _fields_length(fields: List[Dict[str, Any]]) -> int:
    last = fields[-1]
    return last["byte_offset"] + last["length"]


# ── comparams, protocol stack, protocol layer ────────────────────────────────

_PROTOCOL_DOC = "EDS_Protocols"
_CAN_PROTOCOL = "UDS_CAN"
_DOIP_PROTOCOL = "UDS_Ethernet_DoIP"


def _subset(name: str, category: str, simple: List[Tuple[str, str, str]],
            complex_: Optional[Tuple[str, List[Tuple[str, str, str]]]]) -> ComparamSubset:
    """A COMPARAM-SUBSET: simple comparams (name, class, default) and one
    optional complex comparam (name, [sub-params])."""
    ids = _Ids(name, DocType.COMPARAM_SUBSET)
    uint = DataObjectProperty(
        odx_id=ids.id(f"{name}.DOP.UINT32"), short_name="UINT32",
        compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                          physical_type=DataType.A_UINT32,
                                          internal_type=DataType.A_UINT32),
        diag_coded_type=_uint(32), physical_type=PhysicalType(base_data_type=DataType.A_UINT32))
    text = DataObjectProperty(
        odx_id=ids.id(f"{name}.DOP.ASCII"), short_name="ASCII",
        compu_method=IdenticalCompuMethod(category=CompuCategory.IDENTICAL,
                                          physical_type=DataType.A_UNICODE2STRING,
                                          internal_type=DataType.A_UNICODE2STRING),
        diag_coded_type=MinMaxLengthType(base_data_type=DataType.A_ASCIISTRING, min_length=1,
                                         max_length=128, termination=Termination.END_OF_PDU,
                                         base_type_encoding=Encoding.ISO_8859_1),
        physical_type=PhysicalType(base_data_type=DataType.A_UNICODE2STRING))

    def comparam(local: str, cp: str, cls: str, default: str) -> Comparam:
        return Comparam(odx_id=ids.id(f"{name}.{local}"), short_name=cp, param_class=cls,
                        cptype=StandardizationLevel.STANDARD, cpusage=Usage.ECU_COMM,
                        physical_default_value_raw=default,
                        dop_ref=_ref((text if cp == "CP_ECULayerShortName" else uint).odx_id))

    subset = ComparamSubset(
        odx_id=ids.id(name), short_name=name, category=category,
        comparams=NamedItemList([comparam(cp, cp, cls, d) for cp, cls, d in simple]),
        data_object_props=NamedItemList([uint, text]))
    if complex_:
        cname, subs = complex_
        subset.complex_comparams.append(ComplexComparam(
            odx_id=ids.id(f"{name}.{cname}"), short_name=cname, param_class="UNIQUE_ID",
            cptype=StandardizationLevel.STANDARD, cpusage=Usage.ECU_COMM,
            allow_multiple_values_raw=True,
            subparams=NamedItemList([comparam(f"{cname}.{cp}", cp, cls, d) for cp, cls, d in subs])))
    return subset


def _comparam_ref(subset: ComparamSubset, name: str) -> OdxLinkRef:
    for item in [*subset.comparams, *subset.complex_comparams]:
        if item.short_name == name:
            return _ref(item.odx_id)
    raise KeyError(f"{subset.short_name} has no {name}")


def build_database(desc: Dict[str, Any]) -> Database:
    """The ODX database (an odxtools Database) for one ECU description."""
    transport = desc["transport"]
    timing = desc["timing"]

    app = _subset("ISO_14229_5", "APPLICATION",
                  [("CP_P2Max", "TIMING", "50000"), ("CP_P2Star", "TIMING", "5000000")], None)
    subsets = [app]
    stacks, protocols, instances = [], [], []
    spec_ids = _Ids("EDS_ComparamSpec", DocType.COMPARAM_SPEC)

    def app_refs(protocol: str) -> List[ComparamInstance]:
        return [ComparamInstance(value=str(timing["p2_server_max_ms"] * 1000),
                                 spec_ref=_comparam_ref(app, "CP_P2Max"), protocol_snref=protocol),
                ComparamInstance(value=str(timing["p2_star_server_max_ms"] * 1000),
                                 spec_ref=_comparam_ref(app, "CP_P2Star"), protocol_snref=protocol)]

    ecu = short_name(desc["ecu"]["name"])
    if "can" in transport:
        can = transport["can"]
        sub = _subset("ISO_15765_2", "TRANSPORT",
                      [("CP_CanPhysReqId", "COM", "0"), ("CP_CanRespUSDTId", "COM", "0"),
                       ("CP_CanFuncReqId", "COM", "0")],
                      ("CP_UniqueRespIdTable", [("CP_CanPhysReqId", "UNIQUE_ID", "0"),
                                                ("CP_CanRespUSDTId", "UNIQUE_ID", "0"),
                                                ("CP_ECULayerShortName", "UNIQUE_ID", "None")]))
        subsets.append(sub)
        stack = "ISO_15765_3_on_ISO_15765_2"
        stacks.append(ProtStack(odx_id=spec_ids.id(f"PROT_STACK.{stack}"), short_name=stack,
                                pdu_protocol_type=stack, physical_link_type="ISO_11898_2_DWCAN",
                                comparam_subset_refs=[_ref(app.odx_id), _ref(sub.odx_id)]))
        protocols.append((_CAN_PROTOCOL, stack))
        req, resp = str(int(can["request_id"], 16)), str(int(can["response_id"], 16))
        instances += [
            ComparamInstance(value=req, spec_ref=_comparam_ref(sub, "CP_CanPhysReqId"), protocol_snref=_CAN_PROTOCOL),
            ComparamInstance(value=resp, spec_ref=_comparam_ref(sub, "CP_CanRespUSDTId"), protocol_snref=_CAN_PROTOCOL),
            ComparamInstance(value=[req, resp, ecu], spec_ref=_comparam_ref(sub, "CP_UniqueRespIdTable"),
                             protocol_snref=_CAN_PROTOCOL),
        ]
        if can.get("functional_request_id"):
            instances.append(ComparamInstance(value=str(int(can["functional_request_id"], 16)),
                                              spec_ref=_comparam_ref(sub, "CP_CanFuncReqId"),
                                              protocol_snref=_CAN_PROTOCOL))
        instances += app_refs(_CAN_PROTOCOL)
    if "doip" in transport:
        doip = transport["doip"]
        sub = _subset("ISO_13400_2", "TRANSPORT",
                      [("CP_DoIPLogicalGatewayAddress", "COM", "0"),
                       ("CP_DoIPLogicalFunctionalAddress", "COM", "65535"),
                       ("CP_DoIPLogicalTesterAddress", "COM", "3584")],
                      ("CP_UniqueRespIdTable", [("CP_DoIPLogicalEcuAddress", "UNIQUE_ID", "0"),
                                                ("CP_DoIPSecondaryLogicalECUResponseAddress", "UNIQUE_ID", "0"),
                                                ("CP_ECULayerShortName", "UNIQUE_ID", "None")]))
        subsets.append(sub)
        stack = "ISO_14229_5_on_ISO_13400_2"
        stacks.append(ProtStack(odx_id=spec_ids.id(f"PROT_STACK.{stack}"), short_name=stack,
                                pdu_protocol_type=stack, physical_link_type="IEEE_802_3",
                                comparam_subset_refs=[_ref(app.odx_id), _ref(sub.odx_id)]))
        protocols.append((_DOIP_PROTOCOL, stack))
        logical = str(int(doip["logical_address"], 16))
        instances += [
            # EDS is a single ECU that is its own DoIP entity: the gateway
            # address is its logical address.
            ComparamInstance(value=logical, spec_ref=_comparam_ref(sub, "CP_DoIPLogicalGatewayAddress"),
                             protocol_snref=_DOIP_PROTOCOL),
            ComparamInstance(value=str(int(doip["source_address"], 16)),
                             spec_ref=_comparam_ref(sub, "CP_DoIPLogicalTesterAddress"),
                             protocol_snref=_DOIP_PROTOCOL),
            ComparamInstance(value=[logical, "0", ecu], spec_ref=_comparam_ref(sub, "CP_UniqueRespIdTable"),
                             protocol_snref=_DOIP_PROTOCOL),
        ]
        instances += app_refs(_DOIP_PROTOCOL)

    spec = ComparamSpec(odx_id=spec_ids.id("EDS_ComparamSpec"), short_name="EDS_ComparamSpec",
                        prot_stacks=NamedItemList(stacks))
    proto_ids = _Ids(_PROTOCOL_DOC, DocType.CONTAINER)
    proto_dlc = DiagLayerContainer(odx_id=proto_ids.id(f"DLC.{_PROTOCOL_DOC}"), short_name=_PROTOCOL_DOC)
    for pname, stack in protocols:
        proto_dlc.protocols.append(Protocol(diag_layer_raw=ProtocolRaw(
            odx_id=proto_ids.id(f"PROTO.{pname}"), short_name=pname,
            variant_type=DiagLayerType.PROTOCOL, comparam_spec_ref=_ref(spec.odx_id),
            prot_stack_snref=stack)))

    builder = _Builder(desc)
    bv = builder.build(instances, [p for p, _ in protocols])
    ecu_dlc = DiagLayerContainer(odx_id=builder.ids.id(f"DLC.{builder.ecu}"), short_name=builder.ecu)
    ecu_dlc.base_variants.append(BaseVariant(diag_layer_raw=bv))

    db = Database()
    db.short_name = builder.ecu
    for subset in subsets:
        db.comparam_subsets.append(subset)
    db.comparam_specs.append(spec)
    db.diag_layer_containers.append(proto_dlc)
    db.diag_layer_containers.append(ecu_dlc)
    db.refresh()
    return db


def _fixed_time() -> datetime:
    """SOURCE_DATE_EPOCH, else 1980-01-01 (the earliest ZIP time): no wall clock."""
    epoch = os.environ.get("SOURCE_DATE_EPOCH")
    if epoch and epoch.isdigit():
        return datetime.fromtimestamp(int(epoch), tz=timezone.utc)
    return datetime(1980, 1, 1, tzinfo=timezone.utc)


def write_pdx(desc: Dict[str, Any], out_path: str) -> str:
    """Write <ecu>.pdx; return its path. Byte-identical for one description:
    odxtools stamps the time into index.xml and the ZIP entries, so the file is
    rewritten with SOURCE_DATE_EPOCH (or 1980-01-01) instead."""
    db = build_database(desc)
    buf = io.BytesIO()
    odxtools.write_pdx_file(buf, db)  # type: ignore[arg-type]
    stamp = _fixed_time()
    text_stamp = stamp.strftime("%Y-%m-%dT%H:%M:%S")
    zip_stamp = (max(stamp.year, 1980), stamp.month, stamp.day, stamp.hour, stamp.minute, stamp.second)
    with zipfile.ZipFile(io.BytesIO(buf.getvalue())) as src, \
            zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED) as dst:
        for name in sorted(src.namelist()):
            data = src.read(name)
            if name == "index.xml":
                data = re.sub(rb'CREATION-DATE="[^"]*"',
                              b'CREATION-DATE="' + text_stamp.encode() + b'"', data)
            info = zipfile.ZipInfo(name, date_time=zip_stamp)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            dst.writestr(info, data)
    return out_path
