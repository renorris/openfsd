# What the glue calls (c) and hooks (h) in swift, by exported symbol.
# kind  id  module  signature in the short form of tools/norm.py
# tools/gen_targets.py turns this into native/sw_targets.h and stops when a signature is missing or
# ambiguous, or when a hooked function shares its address with another one.

# --- Qt ---
c q_str_utf8       Qt6Core  static QString QString::fromUtf8(char const *, __int64)
c q_str_dtor       Qt6Core  QString::~QString(void)
c q_str_ctor       Qt6Core  QString::QString(void)
c q_json_dtor      Qt6Core  QJsonObject::~QJsonObject(void)
c q_dt_from_ms     Qt6Core  static QDateTime QDateTime::fromMSecsSinceEpoch(__int64)
c q_dt_to_ms       Qt6Core  __int64 QDateTime::toMSecsSinceEpoch(void) const
c q_dt_dtor        Qt6Core  QDateTime::~QDateTime(void)
c q_now_ms         Qt6Core  static __int64 QDateTime::currentMSecsSinceEpoch(void)
c q_type_name      Qt6Core  static QMetaType QMetaType::fromName(QByteArrayView)
c q_type_size      Qt6Core  __int64 QMetaType::sizeOf(void) const
c q_invoke         Qt6Core  static bool QMetaObject::invokeMethodImpl(QObject *, QtPrivate::QSlotObjectBase *, Qt::ConnectionType, void *)
c q_children       Qt6Core  QList<QObject *> const & QObject::children(void) const
c q_obj_name       Qt6Core  QString QObject::objectName(void) const
c q_obj_set_name   Qt6Core  void QObject::setObjectName(QString const &)
c q_delete_later   Qt6Core  void QObject::deleteLater(void)
c q_inherits       Qt6Core  bool QObject::inherits(char const *) const
c q_activate       Qt6Core  static void QMetaObject::activate(QObject *, QMetaObject const *, int, void **)
c q_timer_type     Qt6Core  void QTimer::setTimerType(Qt::TimerType)
c q_method_offset  Qt6Core  int QMetaObject::methodOffset(void) const
c q_signal_index   Qt6Core  int QMetaObject::indexOfSignal(char const *) const
c w_set_visible    Qt6Widgets void QWidget::setVisible(bool)
c w_set_tooltip    Qt6Widgets void QWidget::setToolTip(QString const &)
c w_set_title      Qt6Widgets void QWidget::setWindowTitle(QString const &)
c w_layout         Qt6Widgets QLayout * QWidget::layout(void) const
c w_set_focus      Qt6Widgets void QWidget::setFocus(void)
c w_tab_order      Qt6Widgets static void QWidget::setTabOrder(QWidget *, QWidget *)
c w_label_ctor     Qt6Widgets QLabel::QLabel(QWidget *, QFlags<Qt::WindowType>)
c w_label_text     Qt6Widgets void QLabel::setText(QString const &)
c w_label_format   Qt6Widgets void QLabel::setTextFormat(Qt::TextFormat)
c w_label_wrap     Qt6Widgets void QLabel::setWordWrap(bool)
c w_box_insert     Qt6Widgets void QBoxLayout::insertWidget(int, QWidget *, int, QFlags<Qt::AlignmentFlag>)
c w_tabs_index     Qt6Widgets int QTabWidget::indexOf(QWidget const *) const
c w_tabs_visible   Qt6Widgets void QTabWidget::setTabVisible(int, bool)
c w_btn_click      Qt6Widgets void QAbstractButton::click(void)
c a_set_visible    Qt6Gui   void QAction::setVisible(bool)

# --- units and quantities ---
c u_deg            misc  static physical_quantities::CAngleUnit physical_quantities::CAngleUnit::deg(void)
c u_rad            misc  static physical_quantities::CAngleUnit physical_quantities::CAngleUnit::rad(void)
c u_kts            misc  static physical_quantities::CSpeedUnit physical_quantities::CSpeedUnit::kts(void)
c u_mps            misc  static physical_quantities::CSpeedUnit physical_quantities::CSpeedUnit::m_s(void)
c u_ft             misc  static physical_quantities::CLengthUnit physical_quantities::CLengthUnit::ft(void)
c u_nm             misc  static physical_quantities::CLengthUnit physical_quantities::CLengthUnit::NM(void)
c u_mhz            misc  static physical_quantities::CFrequencyUnit physical_quantities::CFrequencyUnit::MHz(void)
c u_khz            misc  static physical_quantities::CFrequencyUnit physical_quantities::CFrequencyUnit::kHz(void)
c u_s              misc  static physical_quantities::CTimeUnit physical_quantities::CTimeUnit::s(void)
c u_min            misc  static physical_quantities::CTimeUnit physical_quantities::CTimeUnit::min(void)
c angle_ctor       misc  physical_quantities::CAngle::CAngle(double, physical_quantities::CAngleUnit const &)
c speed_ctor       misc  physical_quantities::CSpeed::CSpeed(double, physical_quantities::CSpeedUnit const &)
c length_ctor      misc  physical_quantities::CLength::CLength(double, physical_quantities::CLengthUnit const &)
c freq_ctor        misc  physical_quantities::CFrequency::CFrequency(double, physical_quantities::CFrequencyUnit const &)
c time_ctor        misc  physical_quantities::CTime::CTime(double, physical_quantities::CTimeUnit const &)
c angle_value      misc  double physical_quantities::CPhysicalQuantity<physical_quantities::CAngleUnit, physical_quantities::CAngle>::value(physical_quantities::CAngleUnit) const
c speed_value      misc  double physical_quantities::CPhysicalQuantity<physical_quantities::CSpeedUnit, physical_quantities::CSpeed>::value(physical_quantities::CSpeedUnit) const
c length_value     misc  double physical_quantities::CPhysicalQuantity<physical_quantities::CLengthUnit, physical_quantities::CLength>::value(physical_quantities::CLengthUnit) const
c freq_value       misc  double physical_quantities::CPhysicalQuantity<physical_quantities::CFrequencyUnit, physical_quantities::CFrequency>::value(physical_quantities::CFrequencyUnit) const
c time_value       misc  double physical_quantities::CPhysicalQuantity<physical_quantities::CTimeUnit, physical_quantities::CTime>::value(physical_quantities::CTimeUnit) const

# --- aviation values ---
c cs_ctor          misc  aviation::CCallsign::CCallsign(QString const &, aviation::CCallsign::TypeHint)
c cs_dtor          misc  aviation::CCallsign::~CCallsign(void)
c cs_string        misc  QString const & aviation::CCallsign::asString(void) const
c heading_ctor     misc  aviation::CHeading::CHeading(double, aviation::CHeading::ReferenceNorth, physical_quantities::CAngleUnit const &)
c alt_ctor         misc  aviation::CAltitude::CAltitude(double, aviation::CAltitude::ReferenceDatum, aviation::CAltitude::AltitudeType, physical_quantities::CLengthUnit const &)
c alt_parse        misc  aviation::CAltitude::CAltitude(QString const &, physical_quantities::CPqString::SeparatorMode)
c alt_fp_string    misc  QString aviation::CAltitude::asFpVatsimAltitudeString(void) const
c coord_ctor       misc  geo::CCoordinateGeodetic::CCoordinateGeodetic(double, double, double)
c coord_null       misc  geo::CCoordinateGeodetic::CCoordinateGeodetic(void)
c coord_dtor       misc  geo::CCoordinateGeodetic::~CCoordinateGeodetic(void)
c elev_ctor        misc  geo::CElevationPlane::CElevationPlane(void)
c elev_is_null     misc  bool geo::CElevationPlane::isNull(void) const
c elev_value       misc  double geo::CElevationPlane::getAltitudeValue(physical_quantities::CLengthUnit const &) const
c elev_dtor        misc  geo::CElevationPlane::~CElevationPlane(void)
c gnd_ctor         misc  aviation::COnGroundInfo::COnGroundInfo(aviation::COnGroundInfo::IsOnGround, aviation::COnGroundInfo::OnGroundDetails)
c sit_ctor         misc  aviation::CAircraftSituation::CAircraftSituation(aviation::CCallsign const &, geo::CCoordinateGeodetic const &, aviation::CHeading const &, physical_quantities::CAngle const &, physical_quantities::CAngle const &, physical_quantities::CSpeed const &, geo::CElevationPlane const &)
c sit_dtor         misc  aviation::CAircraftSituation::~CAircraftSituation(void)
c sit_set_gnd      misc  void aviation::CAircraftSituation::setOnGroundInfo(aviation::COnGroundInfo const &)
c sit_set_palt     misc  void aviation::CAircraftSituation::setPressureAltitude(aviation::CAltitude const &)
c sit_copy         misc  aviation::CAircraftSituation::CAircraftSituation(aviation::CAircraftSituation const &)
c sit_callsign     misc  aviation::CCallsign const & aviation::CAircraftSituation::getCallsign(void) const
c sit_lat          misc  geo::CLatitude aviation::CAircraftSituation::latitude(void) const
c sit_lon          misc  geo::CLongitude aviation::CAircraftSituation::longitude(void) const
c sit_alt          misc  aviation::CAltitude const & aviation::CAircraftSituation::getAltitude(void) const
c sit_palt         misc  aviation::CAltitude const & aviation::CAircraftSituation::getPressureAltitude(void) const
c sit_pitch        misc  physical_quantities::CAngle const & aviation::CAircraftSituation::getPitch(void) const
c sit_bank         misc  physical_quantities::CAngle const & aviation::CAircraftSituation::getBank(void) const
c sit_heading      misc  aviation::CHeading const & aviation::CAircraftSituation::getHeading(void) const
c sit_gs           misc  physical_quantities::CSpeed const & aviation::CAircraftSituation::getGroundSpeed(void) const
c sit_velocity     misc  aviation::CAircraftVelocity const & aviation::CAircraftSituation::getVelocity(void) const
c sit_has_velocity misc  bool aviation::CAircraftSituation::hasVelocity(void) const
c sit_on_ground    misc  bool aviation::CAircraftSituation::isOnGround(void) const
c sit_ground_known misc  bool aviation::CAircraftSituation::isOnGroundInfoAvailable(void) const
c sit_is_null      misc  bool aviation::CAircraftSituation::isNull(void) const
c sit_has_elev     misc  bool aviation::CAircraftSituation::hasGroundElevation(void) const
c sit_ground_elev  misc  aviation::CAltitude const & aviation::CAircraftSituation::getGroundElevation(void) const
c sit_set_elev     misc  bool aviation::CAircraftSituation::setGroundElevation(aviation::CAltitude const &, aviation::CAircraftSituation::GndElevationInfo, bool)
c sit_set_pos      misc  void aviation::CAircraftSituation::setPosition(geo::CCoordinateGeodetic const &)
c sit_set_alt      misc  void aviation::CAircraftSituation::setAltitude(aviation::CAltitude const &)
c sit_set_heading  misc  void aviation::CAircraftSituation::setHeading(aviation::CHeading const &)
c sit_set_pitch    misc  void aviation::CAircraftSituation::setPitch(physical_quantities::CAngle const &)
c sit_set_bank     misc  void aviation::CAircraftSituation::setBank(physical_quantities::CAngle const &)
c sit_set_gs       misc  void aviation::CAircraftSituation::setGroundSpeed(physical_quantities::CSpeed const &)
c sit_set_callsign misc  void aviation::CAircraftSituation::setCallsign(aviation::CCallsign const &)
c sit_corrected    misc  aviation::CAltitude aviation::CAircraftSituation::getCorrectedAltitude(bool, aviation::CAircraftSituation::AltitudeCorrection *) const
c gnd_factor_ctor  misc  aviation::COnGroundInfo::COnGroundInfo(double)
c vel_ctor         misc  aviation::CAircraftVelocity::CAircraftVelocity(double, double, double, physical_quantities::CSpeedUnit, double, double, double, physical_quantities::CAngleUnit, physical_quantities::CTimeUnit)
c sit_set_velocity misc  void aviation::CAircraftSituation::setVelocity(aviation::CAircraftVelocity const &)
c ts_set           misc  void ITimestampBased::setMSecsSinceEpoch(__int64)
c ts_get           misc  __int64 ITimestampBased::getMSecsSinceEpoch(void) const
c ts_set_off       misc  void ITimestampWithOffsetBased::setTimeOffsetMs(__int64)
c ts_get_adj       misc  __int64 ITimestampWithOffsetBased::getAdjustedMSecsSinceEpoch(void) const
c xpdr_ctor        misc  aviation::CTransponder::CTransponder(int, aviation::CTransponder::TransponderMode)
c lights_ctor      misc  aviation::CAircraftLights::CAircraftLights(bool, bool, bool, bool, bool, bool, bool, bool)
c light_strobe     misc  bool aviation::CAircraftLights::isStrobeOn(void) const
c light_landing    misc  bool aviation::CAircraftLights::isLandingOn(void) const
c light_taxi       misc  bool aviation::CAircraftLights::isTaxiOn(void) const
c light_beacon     misc  bool aviation::CAircraftLights::isBeaconOn(void) const
c light_nav        misc  bool aviation::CAircraftLights::isNavOn(void) const
c light_logo       misc  bool aviation::CAircraftLights::isLogoOn(void) const
c engines_ctor     misc  aviation::CAircraftEngineList::CAircraftEngineList(void)
c engines_dtor     misc  aviation::CAircraftEngineList::~CAircraftEngineList(void)
c engine_ctor      misc  aviation::CAircraftEngine::CAircraftEngine(int, bool)
c engines_push     misc  void CSequence<aviation::CAircraftEngine>::push_back(aviation::CAircraftEngine const &)
c parts_ctor       misc  aviation::CAircraftParts::CAircraftParts(aviation::CAircraftLights const &, bool, int, bool, aviation::CAircraftEngineList const &, bool, __int64)
c parts_dtor       misc  aviation::CAircraftParts::~CAircraftParts(void)
c parts_full_json  misc  QJsonObject aviation::CAircraftParts::toFullJson(void) const
c parts_lights     misc  aviation::CAircraftLights aviation::CAircraftParts::getLights(void) const
c parts_gear       misc  bool aviation::CAircraftParts::isGearDown(void) const
c parts_spoilers   misc  bool aviation::CAircraftParts::isSpoilersOut(void) const
c parts_flaps      misc  int aviation::CAircraftParts::getFlapsPercent(void) const
c parts_ground     misc  bool aviation::CAircraftParts::isOnGround(void) const
c parts_engines    misc  int aviation::CAircraftParts::getEnginesCount(void) const
c parts_engine_on  misc  bool aviation::CAircraftParts::isEngineOn(int) const

# --- own aircraft ---
c ac_dtor          misc  simulation::CSimulatedAircraft::~CSimulatedAircraft(void)
c ac_lat           misc  geo::CLatitude simulation::CSimulatedAircraft::latitude(void) const
c ac_lon           misc  geo::CLongitude simulation::CSimulatedAircraft::longitude(void) const
c ac_alt           misc  aviation::CAltitude const & simulation::CSimulatedAircraft::getAltitude(void) const
c ac_pitch         misc  physical_quantities::CAngle const & simulation::CSimulatedAircraft::getPitch(void) const
c ac_bank          misc  physical_quantities::CAngle const & simulation::CSimulatedAircraft::getBank(void) const
c ac_heading       misc  aviation::CHeading const & simulation::CSimulatedAircraft::getHeading(void) const
c ac_velocity      misc  aviation::CAircraftVelocity const & simulation::CSimulatedAircraft::getVelocity(void) const
c ac_parts         misc  aviation::CAircraftParts const & simulation::CSimulatedAircraft::getParts(void) const
c ac_xpdr_code     misc  int simulation::CSimulatedAircraft::getTransponderCode(void) const
c ac_xpdr_mode     misc  aviation::CTransponder::TransponderMode simulation::CSimulatedAircraft::getTransponderMode(void) const
c ac_com1          misc  aviation::CComSystem const & simulation::CSimulatedAircraft::getCom1System(void) const
c ac_com2          misc  aviation::CComSystem const & simulation::CSimulatedAircraft::getCom2System(void) const
c ac_type          misc  QString const & simulation::CSimulatedAircraft::getAircraftIcaoCodeDesignator(void) const
c ac_airline       misc  QString const & simulation::CSimulatedAircraft::getAirlineIcaoCodeDesignator(void) const
c ac_set_pilot     misc  void simulation::CSimulatedAircraft::setPilot(network::CUser const &)
c vel_x            misc  double aviation::CAircraftVelocity::getVelocityX(physical_quantities::CSpeedUnit) const
c vel_y            misc  double aviation::CAircraftVelocity::getVelocityY(physical_quantities::CSpeedUnit) const
c vel_z            misc  double aviation::CAircraftVelocity::getVelocityZ(physical_quantities::CSpeedUnit) const
c vel_pitch        misc  double aviation::CAircraftVelocity::getPitchVelocity(physical_quantities::CAngleUnit, physical_quantities::CTimeUnit) const
c vel_roll         misc  double aviation::CAircraftVelocity::getRollVelocity(physical_quantities::CAngleUnit, physical_quantities::CTimeUnit) const
c vel_heading      misc  double aviation::CAircraftVelocity::getHeadingVelocity(physical_quantities::CAngleUnit, physical_quantities::CTimeUnit) const
c com_active       misc  physical_quantities::CFrequency aviation::CModulator<aviation::CComSystem>::getFrequencyActive(void) const
c aware_aircraft   misc  simulation::CSimulatedAircraft simulation::COwnAircraftAware::getOwnAircraft(void) const
c own_aircraft     core  simulation::CSimulatedAircraft context::CContextOwnAircraft::getOwnAircraft(void) const
c in_range         misc  bool simulation::CRemoteAircraftAware::isAircraftInRange(aviation::CCallsign const &) const
c in_this_thread   misc  static bool CThreadUtils::isInThisThread(QObject const *)

# --- flight plan ---
c plan_ctor        misc  aviation::CFlightPlan::CFlightPlan(aviation::CCallsign const &, aviation::CFlightPlanAircraftInfo const &, aviation::CAirportIcaoCode const &, aviation::CAirportIcaoCode const &, aviation::CAirportIcaoCode const &, QDateTime const &, QDateTime const &, physical_quantities::CTime const &, physical_quantities::CTime const &, aviation::CAltitude const &, physical_quantities::CSpeed const &, aviation::CFlightPlan::FlightRules, QString const &, QString const &)
c plan_dtor        misc  aviation::CFlightPlan::~CFlightPlan(void)
c plan_rules       misc  aviation::CFlightPlan::FlightRules aviation::CFlightPlan::getFlightRules(void) const
c plan_info        misc  aviation::CFlightPlanAircraftInfo aviation::CFlightPlan::getAircraftInfo(void) const
c plan_tas         misc  physical_quantities::CSpeed const & aviation::CFlightPlan::getCruiseTrueAirspeed(void) const
c plan_dep         misc  aviation::CAirportIcaoCode const & aviation::CFlightPlan::getOriginAirportIcao(void) const
c plan_dest        misc  aviation::CAirportIcaoCode const & aviation::CFlightPlan::getDestinationAirportIcao(void) const
c plan_alt_apt     misc  aviation::CAirportIcaoCode const & aviation::CFlightPlan::getAlternateAirportIcao(void) const
c plan_off_plan    misc  QDateTime const & aviation::CFlightPlan::getTakeoffTimePlanned(void) const
c plan_off_actual  misc  QDateTime const & aviation::CFlightPlan::getTakeoffTimeActual(void) const
c plan_altitude    misc  aviation::CAltitude const & aviation::CFlightPlan::getCruiseAltitude(void) const
c plan_enroute     misc  physical_quantities::CTime const & aviation::CFlightPlan::getEnrouteTime(void) const
c plan_fuel        misc  physical_quantities::CTime const & aviation::CFlightPlan::getFuelTime(void) const
c plan_route       misc  QString const & aviation::CFlightPlan::getRoute(void) const
c plan_remarks     misc  QString const & aviation::CFlightPlan::getRemarks(void) const
c info_ctor        misc  aviation::CFlightPlanAircraftInfo::CFlightPlanAircraftInfo(QString)
c info_dtor        misc  aviation::CFlightPlanAircraftInfo::~CFlightPlanAircraftInfo(void)
c info_faa         misc  QString aviation::CFlightPlanAircraftInfo::asFaaString(void) const
c apt_ctor         misc  aviation::CAirportIcaoCode::CAirportIcaoCode(QString const &)
c apt_dtor         misc  aviation::CAirportIcaoCode::~CAirportIcaoCode(void)
c apt_string       misc  QString const & aviation::CAirportIcaoCode::asString(void) const

# --- text, account, status ---
c txt_private      misc  network::CTextMessage::CTextMessage(QString const &, aviation::CCallsign const &, aviation::CCallsign const &)
c txt_radio        misc  network::CTextMessage::CTextMessage(QString const &, physical_quantities::CFrequency const &, aviation::CCallsign const &)
c txt_copy         misc  network::CTextMessage::CTextMessage(network::CTextMessage const &)
c txt_dtor         misc  network::CTextMessage::~CTextMessage(void)
c txt_is_radio     misc  bool network::CTextMessage::isRadioMessage(void) const
c txt_text         misc  QString const & network::CTextMessage::getMessage(void) const
c txt_to           misc  aviation::CCallsign const & network::CTextMessage::getRecipientCallsign(void) const
c txt_freq         misc  physical_quantities::CFrequency const & network::CTextMessage::getFrequency(void) const
c txt_mark_sent    misc  void network::CTextMessage::markAsSent(void)
c txts_ctor        misc  network::CTextMessageList::CTextMessageList(network::CTextMessage const &)
c txts_dtor        misc  network::CTextMessageList::~CTextMessageList(void)
c txts_size        misc  int CSequence<network::CTextMessage>::sizeInt(void) const
c txts_at          misc  network::CTextMessage const & CSequence<network::CTextMessage>::operator[](int) const
c atis_ctor        misc  aviation::CInformationMessage::CInformationMessage(aviation::CInformationMessage::InformationType, QString const &)
c atis_dtor        misc  aviation::CInformationMessage::~CInformationMessage(void)
c user_ctor        misc  network::CUser::CUser(QString const &, QString const &, QString const &, QString const &, aviation::CCallsign const &)
c user_dtor        misc  network::CUser::~CUser(void)
c setup_ctor       misc  network::CFsdSetup::CFsdSetup(QFlags<network::CFsdSetup::SendReceiveDetailsFlag>)
c setup_dtor       misc  network::CFsdSetup::~CFsdSetup(void)
c eco_private      misc  static network::CEcosystem const & network::CEcosystem::privateFsd(void)
c server_ctor      misc  network::CServer::CServer(QString const &, QString const &, QString const &, int, network::CUser const &, network::CFsdSetup const &, network::CEcosystem const &, network::CServer::ServerType, bool)
c server_dtor      misc  network::CServer::~CServer(void)
c status_ctor      misc  network::CConnectionStatus::CConnectionStatus(network::CConnectionStatus::ConnectionStatus)
c status_get       misc  network::CConnectionStatus::ConnectionStatus network::CConnectionStatus::getConnectionStatus(void) const
c mode_observer    misc  bool network::CLoginMode::isObserver(void) const
c msg_ctor         misc  CStatusMessage::CStatusMessage(void)
c msg_text         misc  CStatusMessage::CStatusMessage(StatusSeverity, QString const &)
c msg_dtor         misc  CStatusMessage::~CStatusMessage(void)
c msg_log          misc  static void CLogMessage::preformatted(CStatusMessage const &)

# --- the network client: what it is told ---
c n_status         core  void fsd::CFSDClient::updateConnectionStatus(network::CConnectionStatus)
c n_get_status     core  network::CConnectionStatus fsd::CFSDClient::getConnectionStatus(void) const
c n_mode           core  network::CLoginMode fsd::CFSDClient::getLoginMode(void) const
c n_presets        core  QList<QString> fsd::CFSDClient::getPresetValues(void) const
c n_pilot          core  void fsd::CFSDClient::pilotDataUpdateReceived(aviation::CAircraftSituation const &, aviation::CTransponder const &)
c n_config         core  void fsd::CFSDClient::aircraftConfigReceived(QString const &, QJsonObject const &, __int64)
c n_pilot_gone     core  void fsd::CFSDClient::deletePilotReceived(QString const &)
c n_atc            core  void fsd::CFSDClient::atcDataUpdateReceived(aviation::CCallsign const &, physical_quantities::CFrequency const &, geo::CCoordinateGeodetic const &, physical_quantities::CLength const &)
c n_atc_gone       core  void fsd::CFSDClient::deleteAtcReceived(QString const &)
c n_texts          core  void fsd::CFSDClient::textMessagesReceived(network::CTextMessageList const &)
c n_text_merge     core  void fsd::CFSDClient::consolidateTextMessage(network::CTextMessage const &)
c n_text_sent      core  void fsd::CFSDClient::textMessageSent(network::CTextMessage const &)
c n_plan           core  void fsd::CFSDClient::flightPlanReceived(aviation::CCallsign const &, aviation::CFlightPlan const &)
c n_name           core  void fsd::CFSDClient::realNameResponseReceived(QString const &, QString const &)
c n_caps           core  void fsd::CFSDClient::capabilityResponseReceived(aviation::CCallsign const &, QFlags<network::CClient::Capability>)
c n_com1           core  void fsd::CFSDClient::com1FrequencyResponseReceived(QString const &, physical_quantities::CFrequency const &)
c n_server         core  void fsd::CFSDClient::serverResponseReceived(QString const &, QString const &)
c n_plane          core  void fsd::CFSDClient::planeInformationReceived(QString const &, QString const &, QString const &, QString const &)
c n_plane_model    core  void fsd::CFSDClient::planeInformationFsinnReceived(aviation::CCallsign const &, QString const &, QString const &, QString const &, QString const &)
c n_atis           core  void fsd::CFSDClient::atisReplyReceived(aviation::CCallsign const &, aviation::CInformationMessage const &)
c n_atis_logoff    core  void fsd::CFSDClient::atisLogoffTimeReplyReceived(aviation::CCallsign const &, QString const &)
c n_valid_atc      core  void fsd::CFSDClient::validAtcResponseReceived(QString const &, bool)
c n_kill           core  void fsd::CFSDClient::killRequestReceived(QString const &)
c n_error          core  void fsd::CFSDClient::severeNetworkError(QString const &)

# --- the network client: what it does ---
g h_initiate       core  void fsd::CFSDClient::initiateConnection(std::shared_ptr<QTcpSocket>, QString const &)
h h_pending        core  void fsd::CFSDClient::pendingTimeoutCheck(void)
h h_disconnect     core  void fsd::CFSDClient::disconnectFromServer(void)
h h_simtype        core  void fsd::CFSDClient::setSimType(QFlags<simulation::CSimulatorInfo::SimulatorFlag>)
h h_texts          core  void fsd::CFSDClient::sendTextMessages(network::CTextMessageList const &)
h h_text_group     core  void fsd::CFSDClient::sendTextMessage(fsd::TextMessageGroups, QString const &)
h h_plan           core  void fsd::CFSDClient::sendFlightPlan(aviation::CFlightPlan const &)
h h_query          core  void fsd::CFSDClient::sendClientQuery(fsd::ClientQueryType, aviation::CCallsign const &, QList<QString> const &)
h h_plane_req      core  void fsd::CFSDClient::sendPlaneInfoRequest(aviation::CCallsign const &)
h h_plane_req2     core  void fsd::CFSDClient::sendPlaneInfoRequestFsinn(aviation::CCallsign const &)
g h_line           core  void fsd::CFSDClient::sendMessageString(QString const &)
h h_own_situation  core  bool ISimulator::updateOwnSituationAndGroundElevation(aviation::CAircraftSituation const &)
h h_ground         core  void ISimulator::rememberElevationAndSimulatorCG(aviation::CCallsign const &, simulation::CAircraftModel const &, bool, geo::CElevationPlane const &, physical_quantities::CLength const &)
h h_sim_status     core  void ISimulator::simulatorStatusChanged(QFlags<ISimulator::SimulatorStatusFlag>)
h h_interpolate    misc  simulation::CInterpolationResult simulation::CInterpolatorMulti::getInterpolation(__int64, simulation::CInterpolationAndRenderingSetupPerCallsign const &, unsigned int)
c setup_callsign   misc  aviation::CCallsign const & simulation::CInterpolationAndRenderingSetupPerCallsign::getCallsign(void) const
c res_situation    misc  aviation::CAircraftSituation const & simulation::CInterpolationResult::getInterpolatedSituation(void) const
c res_status       misc  simulation::CInterpolationStatus const & simulation::CInterpolationResult::getInterpolationStatus(void) const
c res_ctor         misc  simulation::CInterpolationResult::CInterpolationResult(void)
c res_dtor         misc  simulation::CInterpolationResult::~CInterpolationResult(void)
c ist_check        misc  void simulation::CInterpolationStatus::setInterpolatedAndCheckSituation(bool, aviation::CAircraftSituation const &)
c ist_valid        misc  bool simulation::CInterpolationStatus::hasValidSituation(void) const
g h_can_connect    misc  static bool network::CNetworkUtils::canConnect(network::CServer const &, QString &, int)

# --- data feeds and the stored account ---
g h_webdata        core  CWebDataServices::CWebDataServices(QFlags<CWebReaderFlags::WebReaderFlag>, db::CDatabaseReaderConfigList const &, QObject *)
c web_has_data     core  bool CWebDataServices::hasDbAircraftData(void) const
c web_read         core  void CWebDataServices::swiftDbModelMatchingEntitiesRead(void)
c web_load_files   core  CStatusMessageList CWebDataServices::initDbCachesFromLocalResourceFiles(bool)
c msgs_dtor        misc  CStatusMessageList::~CStatusMessageList(void)
g h_last_server    core  network::CServer data::CNetworkSetup::getLastServer(void) const
g h_last_vatsim    core  network::CServer data::CNetworkSetup::getLastVatsimServer(void) const
g h_set_last       core  CStatusMessage data::CNetworkSetup::setLastServer(network::CServer const &)
g h_set_vatsim     core  CStatusMessage data::CNetworkSetup::setLastVatsimServer(network::CServer const &)
g h_crash_user     misc  void CCrashHandler::crashAndLogInfoUserName(QString const &)

# --- user interface ---
g h_cur_server     gui   network::CServer components::CLoginComponent::getCurrentServer(void) const
g h_vatsim_tab     gui   bool components::CLoginComponent::isVatsimNetworkTabSelected(void) const
g h_login_ui       gui   void components::CLoginComponent::updateUiConnectState(void)
g h_form_user      gui   network::CUser editors::CPilotForm::getUser(void) const
g h_plan_user      gui   void components::CFlightPlanComponent::prefillWithUserData(network::CUser const &)
h h_press          gui   void components::CLoginComponent::toggleNetworkConnection(void)
h h_sim_model      gui   void components::CLoginComponent::onSimulatorModelChanged(simulation::CAircraftModel const &)
c w_pick_type      gui   bool components::CDbAircraftIcaoSelectorComponent::setAircraftIcao(aviation::CAircraftIcaoCode const &)
c w_overlay        gui   bool COverlayMessagesBase<QFrame>::showOverlayHTMLMessage(QString const &, std::chrono::duration<__int64, std::ratio<1, 1000>>)
c type_ctor        misc  aviation::CAircraftIcaoCode::CAircraftIcaoCode(QString const &, QString const &)
c type_dtor        misc  aviation::CAircraftIcaoCode::~CAircraftIcaoCode(void)
c type_kind        misc  QString const & aviation::CAircraftIcaoCode::getCombinedType(void) const
c type_ok          misc  static bool aviation::CAircraftIcaoCode::isValidDesignator(QString const &)
c type_kind_ok     misc  static bool aviation::CAircraftIcaoCode::isValidCombinedType(QString const &)
c model_type       misc  aviation::CAircraftIcaoCode const & simulation::CAircraftModel::getAircraftIcaoCode(void) const
c model_type_name  misc  QString const & simulation::CAircraftModel::getAircraftIcaoCodeDesignator(void) const
c cs_ok            misc  static bool aviation::CCallsign::isValidAircraftCallsign(QString const &)
h h_title          gui   QString CGuiApplication::setExtraWindowTitle(QString const &, QWidget *) const
g h_new_version    gui   void CGuiApplication::checkNewVersion(bool)
g h_version_list   core  void CApplication::reloadUpdateInfo(void)
h h_metar          core  weather::CMetar context::CContextNetwork::getMetarForAirport(aviation::CAirportIcaoCode const &) const
c w_act_visible    Qt6Gui   void QAction::setVisible(bool)
c w_edit_text      Qt6Widgets void QTextEdit::setText(QString const &)
c w_line_set       Qt6Widgets void QLineEdit::setText(QString const &)
c w_line_get       Qt6Widgets QString QLineEdit::text(void) const
c w_group_title    Qt6Widgets void QGroupBox::setTitle(QString const &)
c q_connect        Qt6Core  static QMetaObject::Connection QObject::connect(QObject const *, char const *, QObject const *, char const *, Qt::ConnectionType)
c q_conn_dtor      Qt6Core  QMetaObject::Connection::~Connection(void)
c g_main_window    gui   static QWidget * CGuiApplication::mainApplicationWidget(void)

# --- lists, JSON and D-Bus answers ---
c q_array_free     Qt6Core  static void QArrayData::deallocate(QArrayData *, __int64, __int64)
c q_app            Qt6Core  static QCoreApplication * QCoreApplication::instance(void)
c q_bytes_ctor     Qt6Core  QByteArray::QByteArray(char const *, __int64)
c q_bytes_dtor     Qt6Core  QByteArray::~QByteArray(void)
c q_bytes_data     Qt6Core  char const * QByteArray::constData(void) const
c q_bytes_size     Qt6Core  __int64 QByteArray::size(void) const
c q_doc_parse      Qt6Core  static QJsonDocument QJsonDocument::fromJson(QByteArray const &, QJsonParseError *)
c q_doc_ctor       Qt6Core  QJsonDocument::QJsonDocument(QJsonObject const &)
c q_doc_object     Qt6Core  QJsonObject QJsonDocument::object(void) const
c q_doc_text       Qt6Core  QByteArray QJsonDocument::toJson(QJsonDocument::JsonFormat) const
c q_doc_dtor       Qt6Core  QJsonDocument::~QJsonDocument(void)
h h_timer_start    Qt6Core  void QTimer::start(int)
c d_error_ctor     Qt6DBus  QDBusError::QDBusError(QDBusError::ErrorType, QString const &)
c d_error_dtor     Qt6DBus  QDBusError::~QDBusError(void)
c d_failed         Qt6DBus  static QDBusPendingCall QDBusPendingCall::fromError(QDBusError const &)
h h_dbus_call      Qt6DBus  QDBusPendingCall QDBusAbstractInterface::asyncCallWithArgumentList(QString const &, QList<QVariant> const &)
# the beat of X-Plane's and FlightGear's plugin, and the first place of a new aircraft
c q_connect_fn     Qt6Core  static QMetaObject::Connection QObjectPrivate::connect(QObject const *, int, QObject const *, QtPrivate::QSlotObjectBase *, Qt::ConnectionType)
c q_signal_no      Qt6Core  int QObjectPrivate::signalIndex(char const *, QMetaObject const **) const
c q_single_shot    Qt6Core  static void QTimer::singleShotImpl(int, Qt::TimerType, QObject const *, QtPrivate::QSlotObjectBase *)
c ac_callsign      misc  aviation::CCallsign const & simulation::CSimulatedAircraft::getCallsign(void) const
c ac_situation     misc  aviation::CAircraftSituation const & simulation::CSimulatedAircraft::getSituation(void) const
h h_add            core  void ISimulator::callPhysicallyAddRemoteAircraft(simulation::CSimulatedAircraft const &)
h h_ident          gui  void components::CTransponderModeSelector::setSelectedTransponderModeStateIdent(void)
c xpdr_mode        misc  aviation::CTransponder::TransponderMode aviation::CTransponder::getTransponderMode(void) const
c xpdr_set_mode    misc  bool aviation::CTransponder::setTransponderMode(aviation::CTransponder::TransponderMode)
h h_cockpit        misc  bool simulation::COwnAircraftAware::updateCockpit(aviation::CComSystem const &, aviation::CComSystem const &, aviation::CTransponder const &, CIdentifier const &)
h h_start_timer    Qt6Core  int QObject::startTimer(int, Qt::TimerType)

# --- voice ---
g v_login          core  bool context::CContextAudioBase::connectAudioWithNetworkCredentials(void)
g v_connect        core  void afv::clients::CAfvClient::connectTo(QString const &, QString const &, QString const &, QString const &)
h v_connected      core  bool afv::clients::CAfvClient::isConnected(void) const
h v_alive          core  bool afv::clients::CAfvClient::isVoiceServerAlive(void) const
h v_mic            core  void afv::clients::CAfvClient::opusDataAvailable(afv::audio::OpusDataAvailableArgs const &)
h v_ptt            core  void afv::clients::CAfvClient::ptt(bool, CIdentifier const &)
h v_audio          core  void afv::clients::CAfvClient::startedAudio(audio::CAudioDeviceInfo const &, audio::CAudioDeviceInfo const &)
h v_effects        core  void afv::clients::CAfvClient::setBypassEffects(bool)
h v_own            core  void afv::clients::CAfvClient::updateFromOwnAircraft(simulation::CSimulatedAircraft const &, bool)
h v_radios         core  void afv::clients::CAfvClient::updateTransceivers(bool)
h v_names          core  void afv::clients::CAfvClient::receivedCallsignsChanged(aviation::CCallsignSet const &, aviation::CCallsignSet const &)
h v_gone           core  afv::clients::CAfvClient::~CAfvClient(void)
c v_heard          core  void afv::clients::CAfvClient::audioOutDataAvailable(afv::AudioRxOnTransceiversDto const &)
c v_status         core  void afv::clients::CAfvClient::connectionStatusChanged(afv::clients::CAfvClient::ConnectionStatus)
c v_set_ptt        core  void afv::clients::CAfvClient::setPtt(bool)
c v_block          core  void afv::clients::CAfvClient::toggleTransmissionCapability(bool)
c v_rx_on          core  bool afv::clients::CAfvClient::isEnabledTransceiver(unsigned short) const
c v_tx_on          core  bool afv::clients::CAfvClient::isTransmittingTransceiver(unsigned short) const
c v_loopback       core  bool afv::clients::CAfvClient::isLoopback(void) const
c v_started        core  bool afv::clients::CAfvClient::isStarted(void) const
h v_add            sound void swift::sound::sample_provider::CBufferedWaveProvider::addSamples(QList<float> const &)
c v_buffered       sound int swift::sound::sample_provider::CBufferedWaveProvider::getBufferedBytes(void) const
h v_rate           sound void swift::sound::codecs::COpusEncoder::setBitRate(int)
c v_codec          opus  opus_encoder_ctl
h v_flag           misc  bool audio::CSettings::isNotificationFlagSet(audio::CNotificationSounds::NotificationFlag) const
c set_ctor         misc  aviation::CCallsignSet::CCallsignSet(QList<QString> const &, aviation::CCallsign::TypeHint)
c set_dtor         misc  aviation::CCallsignSet::~CCallsignSet(void)
c w_line_hint      Qt6Widgets void QLineEdit::setPlaceholderText(QString const &)

# Plain names of what is hooked: the log and the user see them.
n h_initiate connect
n h_pending connection time limit
n h_disconnect disconnect
n h_simtype kind of simulator
n h_texts text messages
n h_text_group text messages to a group
n h_plan flight plan
n h_query questions to others
n h_plane_req aircraft type of others
n h_plane_req2 livery of others
n h_line own network messages
n h_own_situation own aircraft
n h_ground ground below others
n h_sim_status simulator status
n h_interpolate aircraft position
n h_can_connect permission to connect
n h_webdata data from the internet
n h_last_server last server
n h_last_vatsim last VATSIM server
n h_set_last saving the last server
n h_set_vatsim saving the last VATSIM server
n h_crash_user name in crash reports
n h_cur_server chosen server
n h_vatsim_tab choice of network
n h_login_ui login page
n h_form_user account on the login page
n h_plan_user account in the flight plan
n h_press connect button
n h_sim_model simulator's aircraft type
n h_title window title
n h_new_version offer of a newer version
n h_version_list list of newer versions
n h_metar weather report
n h_timer_start timers
n h_dbus_call calls to the simulator
n h_add new aircraft
n h_ident ident button
n h_cockpit radios and transponder
n h_start_timer simulator queue timer
n v_login voice login
n v_connect voice connection
n v_connected voice connection state
n v_alive voice server state
n v_mic microphone
n v_ptt push-to-talk
n v_audio start of the audio devices
n v_effects radio effects
n v_own tuned radios
n v_radios radio switches
n v_names callsigns on the radio
n v_gone end of voice
n v_add received sound
n v_rate microphone codec
n v_flag radio tones
